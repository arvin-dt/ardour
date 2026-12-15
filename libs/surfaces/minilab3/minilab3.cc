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
#include "ardour/mute_control.h"
#include "ardour/selection.h"
#include "ardour/session.h"
#include "ardour/stripable.h"

#include "gtkmm2ext/gui_thread.h"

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
	, _gui (nullptr)
	, bank_start (0)
{
	port_setup ();

	std::string pn_in, pn_out;
	if (probe (pn_in, pn_out)) {
		DEBUG_TRACE (DEBUG::MiniLab3, string_compose ("auto-probe connecting in='%1' out='%2'\n", pn_in, pn_out));
		_async_in->connect (pn_in);
		_async_out->connect (pn_out);
	} else {
		DEBUG_TRACE (DEBUG::MiniLab3, "auto-probe found no matching port\n");
	}

	switch_bank (0);
}

void
MiniLab3::connect_session_signals ()
{
	MIDISurface::connect_session_signals ();

	session->RecordStateChanged.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::record_state_changed, this), this);
	session->TransportStateChange.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::transport_state_changed, this), this);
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

	for (int n = 0; n < 8; ++n) {
		strips[n] = session->get_remote_nth_stripable (base + n, PresentationInfo::Flag (PresentationInfo::Route));
	}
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
			switch_bank (bank_start + 1);
		} else if (bank_start > 0) {
			switch_bank (bank_start - 1);
		}
		break;
	case EncoderPlayhead:
		jump_by_bars (delta);
		break;
	case EncoderMarkers:
		if (delta > 0) {
			next_marker ();
		} else {
			prev_marker ();
		}
		break;
	}
}

void
MiniLab3::encoder_pressed ()
{
	switch (_encoder_mode) {
	case EncoderBank:
		if (strips[0]) {
			std::shared_ptr<AutomationControl> ac = strips[0]->rec_enable_control ();
			if (ac) {
				ac->set_value (!ac->get_value (), Controllable::NoGroup);
			}
		}
		break;
	case EncoderPlayhead:
	case EncoderMarkers:
		goto_start ();
		break;
	}
}

void
MiniLab3::next_bank_page ()
{
	uint32_t const next = bank_start + 8;

	if (session->get_remote_nth_stripable (next, PresentationInfo::Flag (PresentationInfo::Route))) {
		switch_bank (next);
	} else {
		switch_bank (0);
	}

	uint32_t last = bank_start;
	while (last < bank_start + 7 && session->get_remote_nth_stripable (last + 1, PresentationInfo::Flag (PresentationInfo::Route))) {
		++last;
	}

	display_text (_("Bank"), string_compose (_("Tracks %1-%2"), bank_start + 1, last + 1));
}

void
MiniLab3::set_encoder_mode (EncoderMode m)
{
	_encoder_mode = m;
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
		 * separate CC (CCArmSelectedTrack); this one's press/release
		 * value (127/0) is just the plain, unshifted encoder click.
		 */
		if (val >= 65) {
			select_adjacent_track (1);
		} else if (val <= 62) {
			select_adjacent_track (-1);
		} else if (val != 0) {
			encoder_pressed ();
		}
		return;

	case CCArmSelectedTrack:
		if (val != 0) {
			std::shared_ptr<Stripable> s = first_selected_stripable ();
			if (s) {
				std::shared_ptr<AutomationControl> ac = s->rec_enable_control ();
				if (ac) {
					ac->set_value (!ac->get_value (), Controllable::NoGroup);
				}
			}
		}
		return;

	case CCStop:
		if (val != 0) {
			transport_stop ();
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

		ac->set_value (ac->interface_to_internal (iv), Controllable::NoGroup);
		show_control_value (strips[strip_index]->name (), is_pan, ac->get_value ());
	}
}

void
MiniLab3::show_control_value (std::string const& strip_name, bool is_pan, double value)
{
	std::ostringstream os;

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

	std::shared_ptr<AutomationControl> ac = strips[pad]->mute_control ();
	if (!ac) {
		return;
	}

	bool const now_muted = (ac->get_value () == 0.0);
	ac->set_value (now_muted ? 1.0 : 0.0, Controllable::NoGroup);

	if (now_muted) {
		set_pad_color (PadID (Pad1 + pad), 0x7f, 0x00, 0x00);
	} else {
		set_pad_color (PadID (Pad1 + pad), 0x00, 0x7f, 0x00);
	}
}

MiniLab3::~MiniLab3 ()
{
	tear_down_gui ();
	session_connections.drop_connections ();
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
	record_state_changed ();
	return 0;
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
	return MIDISurface::stop_using_device ();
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
	/* "Seems to only be needed for showing text on the display." */
	sysex_write (MidiByteArray (5, 0x02, 0x02, 0x40, 0x6a, 0x21));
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
	if (session->transport_rolling ()) {
		display_text (X_("Ardour"), X_("Playing"));
		set_pad_color (Hold, 0x00, 0x7f, 0x00);
	} else {
		display_text (X_("Ardour"), X_("Stopped"));
		set_pad_color (Hold, 0x7f, 0x00, 0x00);
	}
}

void
MiniLab3::record_state_changed ()
{
	if (session->actively_recording ()) {
		set_pad_color (Pad1, 0x7f, 0x00, 0x00);
	} else {
		set_pad_color (Pad1, 0x00, 0x00, 0x00);
	}
}

XMLNode&
MiniLab3::get_state () const
{
	XMLNode& node (MIDISurface::get_state ());
	node.set_property (X_("encoder-mode"), (int) _encoder_mode);
	node.set_property (X_("tap-tempo-banks"), _tap_tempo_banks);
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

	return 0;
}
