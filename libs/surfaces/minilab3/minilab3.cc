/*
 * Copyright (C) 2026 Ardour contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <regex>
#include <sstream>

#include "pbd/compose.h"
#include "pbd/debug.h"
#include "pbd/error.h"

#include "pbd/controllable.h"

#include "ardour/audioengine.h"
#include "ardour/automation_control.h"
#include "ardour/dB.h"
#include "ardour/debug.h"
#include "ardour/gain_control.h"
#include "ardour/location.h"
#include "ardour/mute_control.h"
#include "ardour/presentation_info.h"
#include "ardour/selection.h"
#include "ardour/session.h"
#include "ardour/stripable.h"

#include "gtkmm2ext/gui_thread.h"

#include "temporal/tempo.h"

#include "midi++/parser.h"
#include "midi++/port.h"

#include "minilab3.h"

#include "pbd/i18n.h"

using namespace ARDOUR;
using namespace PBD;
using namespace ArdourSurface;

#include "pbd/abstract_ui.inc.cc" // instantiate template

/* SysEx header common to every Arturia MiniLab 3 DAW-mode message:
 * F0 00 20 6B 7F 42 ... F7
 */
static const MIDI::byte minilab3_header[] = { 0xf0, 0x00, 0x20, 0x6b, 0x7f, 0x42 };

bool
MiniLab3::available ()
{
	return true;
}

bool
MiniLab3::match_usb (uint16_t vendor, uint16_t device)
{
	return vendor == ARTURIA_VID && device == ARTURIA_MINILAB3_PID;
}

bool
MiniLab3::probe (std::string& i, std::string& o)
{
	std::vector<std::string> midi_inputs;
	std::vector<std::string> midi_outputs;

	AudioEngine::instance()->get_ports ("", DataType::MIDI, PortFlags (IsOutput|IsTerminal), midi_inputs);
	AudioEngine::instance()->get_ports ("", DataType::MIDI, PortFlags (IsInput|IsTerminal), midi_outputs);

	if (midi_inputs.empty () || midi_outputs.empty ()) {
		return false;
	}

	/* The MiniLab 3 exposes four distinct MIDI ports (MIDI, DIN THRU,
	 * MCU/HUI, ALV/Analog Lab V) that all share a "MiniLab[ ]3" prefix.
	 * The DAW-mode SysEx protocol implemented here rides on the plain
	 * "...MIDI" port specifically, so match that one exactly rather
	 * than the whole family. On Linux/PipeWire-JACK the name is
	 * "Minilab3: MIDI (capture)", hence the optional colon.
	 */
	std::regex rx (X_("[Mm]ini[Ll]ab ?3:? MIDI"), std::regex::extended | std::regex::icase);

	auto is_minilab3 = [&rx](std::string const& s) {
		std::string pn = AudioEngine::instance()->get_hardware_port_name_by_name (s);
		return std::regex_search (pn, rx);
	};

	auto pi = std::find_if (midi_inputs.begin (), midi_inputs.end (), is_minilab3);
	auto po = std::find_if (midi_outputs.begin (), midi_outputs.end (), is_minilab3);

	if (pi == midi_inputs.end () || po == midi_outputs.end ()) {
		return false;
	}

	i = *pi;
	o = *po;
	return true;
}

MiniLab3::MiniLab3 (ARDOUR::Session& s)
	: MIDISurface (s, X_("Arturia MiniLab 3"), X_("MiniLab 3"), false)
	, shift_held (false)
	, _encoder_mode (EncoderBank)
	, _tap_tempo_banks (false)
	, _soft_takeover (true)
	, _encoder_press_cycles (true)
	, _pad_mode (PadMute)
	, _pad_track_colors (true)
	, _encoder_double_tap (false)
	, _gui (nullptr)
	, bank_start (0)
	, pending_locate (LocateNone)
	, pending_locate_time (0)
{
	/* Give the surface its own event loop thread, as other MIDISurface
	 * drivers do. Without it, requests queued from other threads (mute
	 * changes from the process thread, track add/remove, selection
	 * changes from the GUI) are never delivered, and MIDI input is
	 * handled in the GUI thread.
	 */
	BaseUI::run ();
	port_setup ();

	std::string pn_in, pn_out;
	if (probe (pn_in, pn_out)) {
		DEBUG_TRACE (DEBUG::MiniLab3, string_compose ("auto-probe connecting in='%1' out='%2'\n", pn_in, pn_out));
		_async_in->connect (pn_in);
		_async_out->connect (pn_out);
	} else {
		DEBUG_TRACE (DEBUG::MiniLab3, "auto-probe found no matching port\n");
	}

	reset_pickup ();
	switch_bank (0);
}

void
MiniLab3::connect_session_signals ()
{
	MIDISurface::connect_session_signals ();

	session->RecordStateChanged.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::record_state_changed, this), this);
	session->TransportStateChange.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::transport_state_changed, this), this);
	session->Located.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::located, this), this);

	/* tracks added, removed or reordered: re-fetch the current bank */
	session->RouteAdded.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::refill_bank, this), this);
	PresentationInfo::Change.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::presentation_info_changed, this, _1), this);
}

void
MiniLab3::connect_to_port_parser (MIDI::Port& port)
{
	MIDISurface::connect_to_port_parser (port);

	MIDI::Parser* p = port.parser ();

	p->channel_controller[0].connect_same_thread (*this, std::bind (&MiniLab3::handle_cc1, this, _1, _2));
	p->channel_note_on[9].connect_same_thread (*this, std::bind (&MiniLab3::handle_pad_note_on, this, _1, _2));
}

int
MiniLab3::note_to_pad_index (int note_number) const
{
	if (note_number >= PAD_NOTE_BASE && note_number < PAD_NOTE_BASE + 8) {
		return note_number - PAD_NOTE_BASE;
	}
	return -1;
}

void
MiniLab3::switch_bank (uint32_t base)
{
	/* don't move to a bank with no tracks in it at all -- several
	 * relative-encoder ticks can arrive for a single physical turn, and
	 * without this we could run bank_start past the last track with no
	 * way back except turning the other way just as many times.
	 */
	if (!session->get_remote_nth_stripable (base, PresentationInfo::Flag (PresentationInfo::Route))) {
		return;
	}

	bank_start = base;

	strip_connections.drop_connections ();

	for (int n = 0; n < 8; ++n) {
		strips[n] = session->get_remote_nth_stripable (base + n, PresentationInfo::Flag (PresentationInfo::Route));

		if (!strips[n]) {
			continue;
		}

		/* track removed: refill the bank from the same position */
		strips[n]->DropReferences.connect (strip_connections, invalidator (*this), std::bind (&MiniLab3::refill_bank, this), this);

		/* keep the pad light in step with whatever it shows, whoever
		 * changes it. Watch all states, so a pad-mode change needs no
		 * reconnection.
		 */
		std::shared_ptr<AutomationControl> acs[] = {
			strips[n]->mute_control (),
			strips[n]->solo_control (),
			strips[n]->rec_enable_control (),
		};
		for (auto const& ac : acs) {
			if (ac) {
				ac->Changed.connect (strip_connections, invalidator (*this), std::bind (&MiniLab3::update_pad, this, n), this);
			}
		}

		/* track colour and selection */
		strips[n]->presentation_info ().PropertyChanged.connect (strip_connections, invalidator (*this), std::bind (&MiniLab3::update_pad, this, n), this);
	}

	/* the controls now point at different parameters */
	reset_pickup ();
	update_all_pads ();
}

void
MiniLab3::presentation_info_changed (PBD::PropertyChange const& what)
{
	/* this also fires for selection changes, which must not refill the
	 * bank (that would reset soft takeover on every Shift+turn).
	 */
	if (what.contains (Properties::order) || what.contains (Properties::hidden)) {
		refill_bank ();
	}
}

void
MiniLab3::refill_bank ()
{
	for (int n = 0; n < 8; ++n) {
		strips[n].reset ();
	}

	/* tracks may have been removed: don't leave the bank past the end */
	uint32_t const base = std::min (bank_start, max_bank_start ());

	strip_connections.drop_connections ();
	switch_bank (base);

	/* no tracks at all: switch_bank() refused, so blank the pads here */
	update_all_pads ();
}

void
MiniLab3::show_bank ()
{
	int count = 0;
	while (count < 8 && strips[count]) {
		++count;
	}

	if (count == 0) {
		display_text (_("Bank"), _("No tracks"));
		return;
	}

	display_text (string_compose (_("Tracks %1-%2"), bank_start + 1, bank_start + count), strips[0]->name ());
}

std::shared_ptr<AutomationControl>
MiniLab3::pad_control (int n) const
{
	if (!strips[n]) {
		return std::shared_ptr<AutomationControl> ();
	}

	switch (_pad_mode) {
	case PadMute:   return strips[n]->mute_control ();
	case PadSolo:   return strips[n]->solo_control ();
	case PadRecArm: return strips[n]->rec_enable_control (); /* busses have none */
	case PadSelect: break;
	}

	return std::shared_ptr<AutomationControl> ();
}

void
MiniLab3::update_pad (int n)
{
	PadID const id = PadID (Pad1 + n);

	if (!strips[n]) {
		set_pad_color (id, 0x00, 0x00, 0x00);
		return;
	}

	/* The "off" colour: the track's colour, or plain white, scaled
	 * down so an active pad clearly stands out. Ardour colours are
	 * 0xRRGGBBAA with 8 bits per channel; the MiniLab takes 7.
	 */
	uint8_t r = 0x7f, g = 0x7f, b = 0x7f;
	if (_pad_track_colors) {
		uint32_t const c = strips[n]->presentation_info ().color ();
		r = (c >> 25) & 0x7f;
		g = (c >> 17) & 0x7f;
		b = (c >> 9) & 0x7f;
	}

	bool active = false;

	if (_pad_mode == PadSelect) {
		active = strips[n]->is_selected ();
	} else {
		std::shared_ptr<AutomationControl> ac = pad_control (n);
		active = ac && ac->get_value () != 0.0;
	}

	if (!active) {
		set_pad_color (id, r / 5, g / 5, b / 5);
		return;
	}

	/* active: Ardour's own button colours, so a pad reads the same as
	 * the mixer strip; Select shows the track colour at full brightness.
	 */
	switch (_pad_mode) {
	case PadMute:   set_pad_color (id, 0x7f, 0x6a, 0x00); break; /* yellow */
	case PadSolo:   set_pad_color (id, 0x00, 0x7f, 0x00); break; /* green */
	case PadRecArm: set_pad_color (id, 0x7f, 0x00, 0x00); break; /* red */
	case PadSelect: set_pad_color (id, r, g, b); break;
	}
}

bool
MiniLab3::encoder_single_tap_timeout ()
{
	/* no second push came in time: it was a single tap */
	encoder_pressed ();
	return false; /* one-shot */
}

void
MiniLab3::cycle_pad_mode ()
{
	PadMode const next = PadMode ((_pad_mode + 1) % (PadSelect + 1));
	set_pad_mode (next);

	char const* name = "";
	switch (next) {
	case PadMute:   name = _("Mute"); break;
	case PadSolo:   name = _("Solo"); break;
	case PadRecArm: name = _("Record-arm"); break;
	case PadSelect: name = _("Select"); break;
	}
	display_text (_("Pads"), name);
}

void
MiniLab3::set_pad_mode (PadMode m)
{
	if (m == _pad_mode) {
		return;
	}
	_pad_mode = m;
	PadModeChanged (); /* EMIT SIGNAL */
	/* may be called from the GUI thread: repaint in the surface thread */
	call_slot (invalidator (*this), std::bind (&MiniLab3::update_all_pads, this));
}

void
MiniLab3::set_pad_track_colors (bool yn)
{
	_pad_track_colors = yn;
	call_slot (invalidator (*this), std::bind (&MiniLab3::update_all_pads, this));
}

void
MiniLab3::schedule_pad_repaint (unsigned int ms)
{
	pad_repaint_connection.disconnect ();
	Glib::RefPtr<Glib::TimeoutSource> timeout = Glib::TimeoutSource::create (ms);
	pad_repaint_connection = timeout->connect (sigc::mem_fun (*this, &MiniLab3::delayed_pad_repaint));
	timeout->attach (main_loop ()->get_context ());
}

bool
MiniLab3::delayed_pad_repaint ()
{
	update_all_pads ();
	return false; /* one-shot */
}

void
MiniLab3::update_all_pads ()
{
	for (int n = 0; n < 8; ++n) {
		update_pad (n);
	}
}

void
MiniLab3::show_toggle (std::shared_ptr<Stripable> s, std::string const& on, std::string const& off, bool state)
{
	if (s) {
		display_text (s->name (), state ? on : off);
	}
}

uint32_t
MiniLab3::route_count () const
{
	uint32_t n = 0;
	while (session->get_remote_nth_stripable (n, PresentationInfo::Flag (PresentationInfo::Route))) {
		++n;
	}
	return n;
}

uint32_t
MiniLab3::max_bank_start () const
{
	/* The faders only cover the first 4 tracks of the bank, so let the
	 * bank go just far enough to put the last track on fader 4. With 4
	 * tracks or fewer the bank never moves.
	 */
	uint32_t const n = route_count ();
	return n > 4 ? n - 4 : 0;
}

void
MiniLab3::stripable_selection_changed ()
{
	/* may be called from the GUI thread: do the work in the surface's
	 * own thread, where everything else touching the bank runs.
	 */
	call_slot (invalidator (*this), std::bind (&MiniLab3::follow_selection, this));
}

void
MiniLab3::follow_selection ()
{
	std::shared_ptr<Stripable> s = first_selected_stripable ();
	if (!s) {
		return;
	}

	/* find the selected track's position among the bankable tracks */
	uint32_t idx = 0;
	std::shared_ptr<Stripable> t;
	while ((t = session->get_remote_nth_stripable (idx, PresentationInfo::Flag (PresentationInfo::Route)))) {
		if (t == s) {
			break;
		}
		++idx;
	}

	if (t) {
		/* move the bank only as far as needed to bring it in */
		uint32_t start = bank_start;
		if (idx < bank_start) {
			start = idx;
		} else if (idx >= bank_start + 8) {
			start = idx - 7;
		}
		start = std::min (start, max_bank_start ());

		if (start != bank_start) {
			switch_bank (start);
		}
	}

	/* the Master bus etc. can be selected too, but aren't in any bank */
	display_text (_("Selected"), s->name ());
}

void
MiniLab3::reset_pickup ()
{
	for (int n = 0; n < NUM_ABS_CONTROLS; ++n) {
		pickup[n].engaged = false;
		pickup[n].last_hw = -1.0;
		pickup[n].last_set = -1.0;
	}
}

void
MiniLab3::set_soft_takeover (bool yn)
{
	_soft_takeover = yn;
	reset_pickup ();
}

bool
MiniLab3::pickup_allows (int idx, double hw, double current)
{
	Pickup& p (pickup[idx]);

	double const prev_hw = p.last_hw;
	p.last_hw = hw;

	if (!_soft_takeover) {
		return true;
	}

	/* the parameter was moved by something else (mouse, automation,
	 * another surface) since we last wrote it: let go of it.
	 */
	if (p.engaged && std::fabs (current - p.last_set) > 0.01) {
		p.engaged = false;
	}

	if (!p.engaged) {
		bool const close = std::fabs (hw - current) <= (1.5 / 127.0);
		bool const crossed = prev_hw >= 0.0 && ((prev_hw - current) * (hw - current) <= 0.0);
		if (close || crossed) {
			p.engaged = true;
		}
	}

	return p.engaged;
}

void
MiniLab3::select_adjacent_track (int delta)
{
	if (delta > 0) {
		session->selection ().select_next_stripable (true, true);
	} else if (delta < 0) {
		session->selection ().select_prev_stripable (true, true);
	}
}

void
MiniLab3::encoder_turned (int delta)
{
	switch (_encoder_mode) {
	case EncoderBank:
		if (delta > 0) {
			if (bank_start < max_bank_start ()) {
				switch_bank (bank_start + 1);
			}
		} else if (bank_start > 0) {
			switch_bank (bank_start - 1);
		}
		show_bank ();
		break;
	case EncoderPlayhead:
		request_locate_feedback (LocatePlayhead);
		jump_by_bars (delta);
		break;
	case EncoderMarkers:
		request_locate_feedback (LocateMarker);
		if (delta > 0) {
			next_marker ();
		} else {
			prev_marker ();
		}
		break;
	}
}

void
MiniLab3::request_locate_feedback (LocateFeedback what)
{
	pending_locate = what;
	pending_locate_time = g_get_monotonic_time ();
}

std::string
MiniLab3::bar_text (samplepos_t pos) const
{
	Temporal::BBT_Time const bbt = Temporal::TempoMap::fetch ()->bbt_at (Temporal::timepos_t (pos));

	if (bbt.beats == 1 && bbt.ticks == 0) {
		return string_compose (_("Bar %1"), bbt.bars);
	}
	return string_compose (_("Bar %1 Beat %2"), bbt.bars, bbt.beats);
}

void
MiniLab3::located ()
{
	LocateFeedback const what = pending_locate;
	pending_locate = LocateNone;

	/* only report jumps we asked for, and only recently: a marker jump
	 * with no marker to go to never locates, and a later locate made
	 * with the mouse must not be reported as ours.
	 */
	if (what == LocateNone || g_get_monotonic_time () - pending_locate_time > 1000000) {
		return;
	}

	samplepos_t const pos = session->transport_sample ();

	if (what == LocatePlayhead) {
		display_text (_("Playhead"), bar_text (pos));
		return;
	}

	/* Find the marker the playhead landed on. If the transport is
	 * rolling it has already moved on a little, so allow some slack.
	 */
	samplecnt_t const slack = session->sample_rate () / 4;
	samplecnt_t best_dist = slack + 1;
	std::string name;

	for (auto const& l : session->locations ()->list ()) {
		if (l->is_cue_marker ()) {
			continue;
		}

		samplecnt_t const ds = std::llabs (pos - l->start ().samples ());
		if (ds < best_dist) {
			best_dist = ds;
			if (l->is_session_range ()) {
				name = _("Session start");
			} else {
				name = l->name ();
			}
		}

		if (!l->is_mark ()) {
			samplecnt_t const de = std::llabs (pos - l->end ().samples ());
			if (de < best_dist) {
				best_dist = de;
				if (l->is_session_range ()) {
					name = _("Session end");
				} else {
					name = string_compose (_("%1 end"), l->name ());
				}
			}
		}
	}

	if (name.empty ()) {
		name = _("Marker");
	}

	display_text (name, bar_text (pos));
}

void
MiniLab3::encoder_pressed ()
{
	if (_encoder_press_cycles) {
		EncoderMode const next = EncoderMode ((_encoder_mode + 1) % (EncoderMarkers + 1));
		set_encoder_mode (next);

		char const* name = "";
		switch (next) {
		case EncoderBank:     name = _("Bank tracks"); break;
		case EncoderPlayhead: name = _("Playhead"); break;
		case EncoderMarkers:  name = _("Markers"); break;
		}
		display_text (_("Encoder"), name);
		return;
	}

	switch (_encoder_mode) {
	case EncoderBank:
		if (strips[0]) {
			std::shared_ptr<AutomationControl> ac = strips[0]->rec_enable_control ();
			if (ac) {
				bool const armed = !ac->get_value ();
				ac->set_value (armed, Controllable::NoGroup);
				show_toggle (strips[0], _("Armed"), _("Disarmed"), armed);
			}
		}
		break;
	case EncoderPlayhead:
	case EncoderMarkers:
		goto_start ();
		display_text (X_("Ardour"), _("Go to start"));
		break;
	}
}

void
MiniLab3::next_bank_page ()
{
	uint32_t const max_start = max_bank_start ();

	if (bank_start >= max_start) {
		/* already showing the last tracks: wrap around */
		switch_bank (0);
	} else {
		switch_bank (std::min (bank_start + 8, max_start));
	}

	show_bank ();
}

void
MiniLab3::set_encoder_mode (EncoderMode m)
{
	if (m == _encoder_mode) {
		return;
	}
	_encoder_mode = m;
	EncoderModeChanged (); /* EMIT SIGNAL */
}

void
MiniLab3::handle_cc1 (MIDI::Parser&, MIDI::EventTwoBytes* ev)
{
	int const cc = ev->controller_number;
	int const val = ev->value;

	DEBUG_TRACE (DEBUG::MiniLab3, string_compose ("ch1 CC %1 = %2 (strips[0]=%3)\n", cc, val, (void*) strips[0].get ()));

	switch (cc) {
	case CCShift:
		shift_held = (val != 0);
		if (!shift_held) {
			/* the keyboard shows its own Shift-layer pad lights while
			 * Shift is held, and resets the pads to white when it
			 * leaves that layer: repaint once it has done so.
			 */
			schedule_pad_repaint (150);
		}
		return;

	case CCEncoder:
		/* relative encoder: ~65-72 = clockwise steps, ~55-62 = counter-clockwise */
		if (val >= 65) {
			encoder_turned (1);
		} else if (val <= 62) {
			encoder_turned (-1);
		}
		return;

	case CCEncoderSW:
		/* On real hardware, holding Shift repurposes this CC to also
		 * carry relative rotation ticks (same ~55-72 range as
		 * CCEncoder above) for track browsing. Shift + Press is a
		 * separate CC (CCArmSelectedTrack), and so is the plain press
		 * (CCEncoderPress). Ignore 0 and 127 in case either is ever
		 * sent here: they would otherwise read as rotation steps.
		 */
		if (val == 0 || val == 127) {
			return;
		} else if (val > 64) {
			select_adjacent_track (1);
		} else if (val < 64) {
			select_adjacent_track (-1);
		}
		return;

	case CCEncoderPress:
		/* 0 = push, 127 = release (see CCEncoderPress) */
		if (val != 0) {
			/* release: its timing is unreliable (see
			 * encoder_double_tap()), so it isn't used.
			 */
			return;
		}

		if (!_encoder_double_tap) {
			/* act straight away on push */
			encoder_pressed ();
			return;
		}

		if (single_tap_connection.connected ()) {
			/* second push in time: double tap */
			single_tap_connection.disconnect ();
			cycle_pad_mode ();
			return;
		}

		{
			Glib::RefPtr<Glib::TimeoutSource> timeout = Glib::TimeoutSource::create (DOUBLE_TAP_MS);
			single_tap_connection = timeout->connect (sigc::mem_fun (*this, &MiniLab3::encoder_single_tap_timeout));
			timeout->attach (main_loop ()->get_context ());
		}
		return;

	case CCArmSelectedTrack:
		if (val != 0) {
			std::shared_ptr<Stripable> s = first_selected_stripable ();
			if (s) {
				std::shared_ptr<AutomationControl> ac = s->rec_enable_control ();
				if (ac) {
					bool const armed = !ac->get_value ();
					ac->set_value (armed, Controllable::NoGroup);
					show_toggle (s, _("Armed"), _("Disarmed"), armed);
				}
			}
		}
		return;

	case CCStop:
		if (val != 0) {
			if (session->transport_stopped_or_stopping ()) {
				/* Stop while already stopped: return to the start */
				goto_start ();
				display_text (X_("Ardour"), _("Go to start"));
			} else {
				transport_stop ();
			}
		}
		return;

	case CCPlay:
		if (val != 0) {
			session->request_roll ();
		}
		return;

	case CCRecord:
		if (val != 0) {
			set_record_enable (!get_record_enabled ());
		}
		return;

	case CCLoop:
		if (val != 0) {
			loop_toggle ();
		}
		return;

	case CCTapTempo:
		/* Ardour has no tap-tempo primitive, so this pad is free to
		 * be used for banking if the user enabled that.
		 */
		if (val != 0 && _tap_tempo_banks) {
			next_bank_page ();
		}
		return;

	default:
		break;
	}

	int strip_index = -1;
	bool is_pan = false;

	switch (cc) {
	case CCFader1: strip_index = 0; break;
	case CCFader2: strip_index = 1; break;
	case CCFader3: strip_index = 2; break;
	case CCFader4: strip_index = 3; break;
	case CCKnob1:  strip_index = 0; is_pan = true; break;
	case CCKnob2:  strip_index = 1; is_pan = true; break;
	case CCKnob3:  strip_index = 2; is_pan = true; break;
	case CCKnob4:  strip_index = 3; is_pan = true; break;
	case CCKnob5:  strip_index = 4; is_pan = true; break;
	case CCKnob6:  strip_index = 5; is_pan = true; break;
	case CCKnob7:  strip_index = 6; is_pan = true; break;
	case CCKnob8:  strip_index = 7; is_pan = true; break;
	default: return;
	}

	if (strip_index < 0 || !strips[strip_index]) {
		return;
	}

	std::shared_ptr<AutomationControl> ac = is_pan ?
		strips[strip_index]->pan_azimuth_control () :
		strips[strip_index]->gain_control ();

	if (ac) {
		double iv = val / 127.0;

		if (is_pan) {
			/* on real hardware these knobs report a decreasing CC value
			 * as they are turned clockwise; invert so clockwise always
			 * means "more to the right", matching user expectation.
			 */
			iv = 1.0 - iv;
		}

		int const pidx = is_pan ? 4 + strip_index : strip_index;
		double const current = ac->internal_to_interface (ac->get_value ());

		if (!pickup_allows (pidx, iv, current)) {
			/* not caught up yet: show where the parameter is, and
			 * which way to move the control to reach it. iv is already
			 * in "up = fader up / knob clockwise" terms (pan was
			 * inverted above), so no per-type flip is needed.
			 */
			show_control_value (strips[strip_index]->name (), is_pan, ac->get_value (), current > iv ? 1 : -1);
			return;
		}

		ac->set_value (ac->interface_to_internal (iv), Controllable::NoGroup);
		pickup[pidx].last_set = ac->internal_to_interface (ac->get_value ());
		show_control_value (strips[strip_index]->name (), is_pan, ac->get_value ());
	}
}

void
MiniLab3::show_control_value (std::string const& strip_name, bool is_pan, double value, int pickup_dir)
{
	std::ostringstream os;

	if (pickup_dir != 0) {
		/* soft takeover hasn't caught the parameter yet */
		os << (pickup_dir > 0 ? ">> " : "<< ");
	}

	if (is_pan) {
		int pct = lrint ((value - 0.5) * 200.0);
		if (pct == 0) {
			os << _("Pan C");
		} else {
			os << "Pan " << std::abs (pct) << (pct < 0 ? "L" : "R");
		}
	} else {
		os << "Vol " << std::fixed << std::setprecision (1) << accurate_coefficient_to_dB (value) << " dB";
	}

	display_text (strip_name, os.str ());
}

void
MiniLab3::handle_pad_note_on (MIDI::Parser&, MIDI::EventTwoBytes* ev)
{
	if (ev->velocity == 0) {
		return;
	}

	int const pad = note_to_pad_index (ev->note_number);
	if (pad < 0 || !strips[pad]) {
		return;
	}

	if (_pad_mode == PadSelect) {
		/* follow_selection() shows "Selected / <name>" */
		set_stripable_selection (strips[pad]);
		return;
	}

	std::shared_ptr<AutomationControl> ac = pad_control (pad);
	if (!ac) {
		/* e.g. Rec-arm on a bus */
		return;
	}

	bool const on = (ac->get_value () == 0.0);
	ac->set_value (on ? 1.0 : 0.0, Controllable::NoGroup);

	/* the pad light is repainted by update_pad() once the change has
	 * actually happened (these are applied in the process thread).
	 */
	switch (_pad_mode) {
	case PadMute:   show_toggle (strips[pad], _("Muted"), _("Unmuted"), on); break;
	case PadSolo:   show_toggle (strips[pad], _("Soloed"), _("Unsoloed"), on); break;
	case PadRecArm: show_toggle (strips[pad], _("Armed"), _("Disarmed"), on); break;
	case PadSelect: break;
	}
}

MiniLab3::~MiniLab3 ()
{
	single_tap_connection.disconnect ();
	pad_repaint_connection.disconnect ();
	pad_refresh_connection.disconnect ();
	strip_connections.drop_connections ();
	session_connections.drop_connections ();
	BaseUI::quit ();
	tear_down_gui ();

	/* "DAW Disconnect", the counterpart of the connect message sent by
	 * send_init_sequence(): hands the pads and display back to the
	 * keyboard's own (standalone) colours and screens. The bytes come
	 * from community documentation of Arturia's protocol, see
	 * https://forum.arturia.com/t/sysex-protocol-documentation/5746
	 * MIDISurface::drop() drains the output port afterwards, so this
	 * still goes out when Ardour quits or the surface is turned off.
	 */
	send_daw_disconnect ();

	MIDISurface::drop ();
}

std::string
MiniLab3::input_port_name () const
{
	return X_(":[Mm]ini[Ll]ab ?3:? MIDI");
}

std::string
MiniLab3::output_port_name () const
{
	return X_(":[Mm]ini[Ll]ab ?3:? MIDI");
}

int
MiniLab3::set_active (bool yn)
{
	DEBUG_TRACE (DEBUG::MiniLab3, string_compose ("set_active(%1) called, was active=%2\n", yn, active ()));

	if (yn == active ()) {
		return 0;
	}

	if (yn) {
		if (device_acquire ()) {
			return -1;
		}
		begin_using_device ();
	} else {
		stop_using_device ();
		device_release ();
	}

	ControlProtocol::set_active (yn);
	return 0;
}

int
MiniLab3::begin_using_device ()
{
	MIDISurface::begin_using_device ();
	send_device_inquiry ();
	send_init_sequence ();
	transport_state_changed ();
	update_all_pads ();

	pad_refresh_connection.disconnect ();
	Glib::RefPtr<Glib::TimeoutSource> timeout = Glib::TimeoutSource::create (PAD_REFRESH_MS);
	pad_refresh_connection = timeout->connect (sigc::mem_fun (*this, &MiniLab3::pad_refresh));
	timeout->attach (main_loop ()->get_context ());

	return 0;
}

bool
MiniLab3::pad_refresh ()
{
	/* leave the keyboard's own Shift-layer lights alone while Shift is
	 * (as far as we know) held
	 */
	if (!shift_held) {
		update_all_pads ();
	}
	return true; /* keep running */
}

void
MiniLab3::send_device_inquiry ()
{
	/* Standard MIDI universal device inquiry. The reply's Family ID /
	 * Family Member ID fields are checked in handle_midi_sysex() against
	 * the values confirmed against real hardware, as a sanity check on
	 * top of the MIDI port-name match done in probe().
	 */
	DEBUG_TRACE (DEBUG::MiniLab3, "sending device inquiry\n");
	write (MidiByteArray (6, 0xf0, 0x7e, 0x7f, 0x06, 0x01, 0xf7));
}

void
MiniLab3::handle_midi_sysex (MIDI::Parser&, MIDI::byte* buf, size_t count)
{
	/* Standard MIDI identity reply:
	 * F0 7E <device-id> 06 02 <manufacturer-id x3> <family-lo> <family-hi> <member-lo> <member-hi> <version x4> F7
	 * Arturia's manufacturer ID is 00 20 6B.
	 */
	/* Pad bank report from the keyboard: F0 00 20 6B 7F 42 02 00 40 63 <bank> F7.
	 * It has just reset the pad colours to white; put ours back.
	 */
	if (count >= 12 && buf[0] == 0xf0 && buf[1] == 0x00 && buf[2] == 0x20 && buf[3] == 0x6b &&
	    buf[4] == 0x7f && buf[5] == 0x42 && buf[6] == 0x02 && buf[7] == 0x00 &&
	    buf[8] == 0x40 && buf[9] == 0x63) {
		DEBUG_TRACE (DEBUG::MiniLab3, string_compose ("keyboard reports pad bank %1\n", (int) buf[10]));
		schedule_pad_repaint (50);
		return;
	}

	if (count >= 12 && buf[0] == 0xf0 && buf[1] == 0x7e && buf[3] == 0x06 && buf[4] == 0x02 &&
	    buf[5] == 0x00 && buf[6] == 0x20 && buf[7] == 0x6b) {
		DEBUG_TRACE (DEBUG::MiniLab3, string_compose ("device inquiry reply, family=%1 %2 member=%3 %4\n",
		                                               (int) buf[8], (int) buf[9], (int) buf[10], (int) buf[11]));

		if (buf[8] != MINILAB3_FAMILY_LO || buf[9] != MINILAB3_FAMILY_HI ||
		    buf[10] != MINILAB3_MEMBER_LO || buf[11] != MINILAB3_MEMBER_HI) {
			PBD::warning << string_compose (_("MiniLab3: device inquiry reply (family %1 %2, member %3 %4) does not "
			                                   "match the confirmed MiniLab 3 identity -- the MIDI port matched by "
			                                   "name may belong to a different Arturia device"),
			                                 (int) buf[8], (int) buf[9], (int) buf[10], (int) buf[11])
			         << endmsg;
		}
	}
}

int
MiniLab3::stop_using_device ()
{
	/* Don't send DAW Disconnect here: stop_using_device() also runs
	 * when a port connection changes, and the keyboard would then drop
	 * out of DAW mode while Ardour still expects to control it. It is
	 * sent from the destructor instead.
	 */
	pad_refresh_connection.disconnect ();
	return MIDISurface::stop_using_device ();
}

void
MiniLab3::send_daw_disconnect ()
{
	if (_output_port) {
		sysex_write (MidiByteArray (5, 0x02, 0x02, 0x40, 0x6a, 0x20));
	}
}

void
MiniLab3::sysex_write (MidiByteArray const& body)
{
	MidiByteArray msg (sizeof (minilab3_header), const_cast<MIDI::byte*> (minilab3_header));
	msg << body;
	msg << (MIDI::byte) 0xf7;

	if (DEBUG_ENABLED (DEBUG::MiniLab3)) {
		std::ostringstream os;
		os << "sending sysex:" << std::hex;
		for (auto b : msg) {
			os << " " << (int) b;
		}
		os << std::dec << "\n";
		DEBUG_TRACE (DEBUG::MiniLab3, os.str ());
	}

	write (msg);
}

void
MiniLab3::send_init_sequence ()
{
	/* "DAW Connect". Also needed for showing text on the display. */
	sysex_write (MidiByteArray (5, 0x02, 0x02, 0x40, 0x6a, 0x21));

	/* "Select Pad Bank" A, from community documentation of Arturia's
	 * protocol: https://forum.arturia.com/t/sysex-protocol-documentation/5746
	 * Without it the keyboard announces its pad bank on the first touch
	 * after connecting and resets the pad colours. In DAW mode both
	 * banks send the same notes, so forcing A loses nothing.
	 */
	sysex_write (MidiByteArray (5, 0x02, 0x00, 0x40, 0x63, 0x00));
}

void
MiniLab3::set_pad_color (PadID id, uint8_t r, uint8_t g, uint8_t b)
{
	MidiByteArray body (6, 0x02, 0x02, 0x16, (MIDI::byte) id, (MIDI::byte) (r & 0x7f), (MIDI::byte) (g & 0x7f));
	body << (MIDI::byte) (b & 0x7f);
	sysex_write (body);
}

void
MiniLab3::display_text (std::string const& line1, std::string const& line2)
{
	/* "First line smaller font and left-aligned": F0 ... 04 02 60 01 S1 00 02 S2 F7 */
	MidiByteArray body;
	body << (MIDI::byte) 0x04 << (MIDI::byte) 0x02 << (MIDI::byte) 0x60 << (MIDI::byte) 0x01;
	for (char c : line1) {
		body << (MIDI::byte) c;
	}
	body << (MIDI::byte) 0x00 << (MIDI::byte) 0x02;
	for (char c : line2) {
		body << (MIDI::byte) c;
	}
	sysex_write (body);
}

void
MiniLab3::transport_state_changed ()
{
	std::string status;

	if (session->actively_recording ()) {
		status = _("Recording");
	} else if (session->transport_rolling ()) {
		status = _("Playing");
	} else {
		status = _("Stopped");
	}

	display_text (X_("Ardour"), status);

	if (session->transport_rolling ()) {
		set_pad_color (Hold, 0x00, 0x7f, 0x00);
	} else {
		set_pad_color (Hold, 0x7f, 0x00, 0x00);
	}
}

void
MiniLab3::record_state_changed ()
{
	/* Pad 1 is now dedicated to showing track 1's mute state, so the
	 * record status goes on the display instead.
	 */
	transport_state_changed ();
}

XMLNode&
MiniLab3::get_state () const
{
	XMLNode& node (MIDISurface::get_state ());
	node.set_property (X_("encoder-mode"), (int) _encoder_mode);
	node.set_property (X_("tap-tempo-banks"), _tap_tempo_banks);
	node.set_property (X_("soft-takeover"), _soft_takeover);
	node.set_property (X_("encoder-press-cycles"), _encoder_press_cycles);
	node.set_property (X_("pad-mode"), (int) _pad_mode);
	node.set_property (X_("pad-track-colors"), _pad_track_colors);
	node.set_property (X_("encoder-double-tap"), _encoder_double_tap);
	return node;
}

int
MiniLab3::set_state (const XMLNode& node, int version)
{
	if (MIDISurface::set_state (node, version)) {
		return -1;
	}

	int m;
	if (node.get_property (X_("encoder-mode"), m) && m >= EncoderBank && m <= EncoderMarkers) {
		_encoder_mode = EncoderMode (m);
	}

	node.get_property (X_("tap-tempo-banks"), _tap_tempo_banks);
	node.get_property (X_("soft-takeover"), _soft_takeover);
	node.get_property (X_("encoder-press-cycles"), _encoder_press_cycles);

	int pm;
	if (node.get_property (X_("pad-mode"), pm) && pm >= PadMute && pm <= PadSelect) {
		_pad_mode = PadMode (pm);
	}
	node.get_property (X_("pad-track-colors"), _pad_track_colors);
	node.get_property (X_("encoder-double-tap"), _encoder_double_tap);

	/* the pads may already be lit with the defaults */
	call_slot (invalidator (*this), std::bind (&MiniLab3::update_all_pads, this));

	return 0;
}
