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

#include <regex>
#include <sstream>

#include "pbd/compose.h"
#include "pbd/debug.h"
#include "pbd/error.h"

#include "ardour/audioengine.h"
#include "ardour/debug.h"
#include "ardour/session.h"

#include "gtkmm2ext/gui_thread.h"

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
	/* Product ID not yet confirmed -- only vendor is checked for now,
	 * so this is not wired into the ControlProtocolDescriptor yet. See
	 * minilab3.h for how to find the real PID.
	 */
	return vendor == ARTURIA_VID;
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
	 * than the whole family.
	 */
	std::regex rx (X_("MiniLab ?3 MIDI"), std::regex::extended | std::regex::icase);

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

	session->RecordStateChanged.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::record_state_changed, this), this);
	session->TransportStateChange.connect (session_connections, invalidator (*this), std::bind (&MiniLab3::transport_state_changed, this), this);
}

MiniLab3::~MiniLab3 ()
{
	session_connections.drop_connections ();
	MIDISurface::drop ();
}

std::string
MiniLab3::input_port_name () const
{
	return X_(":MiniLab ?3 MIDI");
}

std::string
MiniLab3::output_port_name () const
{
	return X_(":MiniLab ?3 MIDI");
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
	 * Family Member ID fields would let us positively identify a
	 * MiniLab 3 (as opposed to just matching on MIDI port name), but
	 * those ID values aren't confirmed yet without hardware in hand.
	 * For now this just logs whatever comes back, to capture the real
	 * values the first time this runs against an actual device.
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
	}
}

int
MiniLab3::stop_using_device ()
{
	return 0;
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
	return MIDISurface::get_state ();
}

int
MiniLab3::set_state (const XMLNode& node, int version)
{
	return MIDISurface::set_state (node, version);
}
