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

#ifndef __ardour_minilab3_h__
#define __ardour_minilab3_h__

#include <cstdint>
#include <string>

#include "control_protocol/control_protocol.h"
#include "control_protocol/types.h"

#include "midi_surface/midi_byte_array.h"
#include "midi_surface/midi_surface.h"

namespace MIDI {
	class Parser;
	class Port;
}

namespace ARDOUR {
	class Session;
}

namespace ArdourSurface {

/* Arturia MiniLab 3 "DAW mode" control surface.
 *
 * Protocol reverse-engineered from the DAW integration scripts bundled
 * with Arturia's MIDI Control Center; see
 * https://gist.github.com/Janiczek/04a87c2534b9d1435a1d8159c742d260
 *
 * All SysEx messages share the Arturia header below. The commands used
 * here (init, pad/button RGB, and the two text-display variants) are
 * the ones documented in that gist. There is NO documented explicit
 * "enter/exit DAW mode" SysEx message -- the device appears to just
 * start accepting/sending the DAW-mode CC/Note layout once its DAW
 * mode button is pressed on the hardware itself. This needs to be
 * confirmed against real hardware before relying on it.
 */
class MiniLab3 : public MIDISurface
{
  public:
	MiniLab3 (ARDOUR::Session&);
	~MiniLab3 ();

	static bool available ();
	static bool match_usb (uint16_t, uint16_t);
	static bool probe (std::string&, std::string&);

	std::string input_port_name () const;
	std::string output_port_name () const;

	int set_active (bool yn);

	void stripable_selection_changed () {}

	XMLNode& get_state () const;
	int set_state (const XMLNode&, int version);

  private:
	/* Arturia USB vendor ID. The MiniLab 3 product ID is not yet
	 * confirmed -- fill in once known (e.g. via `ioreg -p IOUSB -l`
	 * or `system_profiler SPUSBDataType` with the device plugged in).
	 */
	enum {
		ARTURIA_VID = 0x1c75,
	};

	/* Button / pad identifiers for the RGB-color SysEx command. */
	enum PadID {
		Shift = 0x00,
		OctaveDown = 0x01,
		Hold = 0x02,
		OctaveUp = 0x03,
		Pad1 = 0x04,
		Pad2 = 0x05,
		Pad3 = 0x06,
		Pad4 = 0x07,
		Pad5 = 0x08,
		Pad6 = 0x09,
		Pad7 = 0x0a,
		Pad8 = 0x0b,
	};

	int device_acquire () { return 0; }
	void device_release () {}

	int begin_using_device ();
	int stop_using_device ();

	void send_init_sequence ();
	void set_pad_color (PadID id, uint8_t r, uint8_t g, uint8_t b);
	void display_text (std::string const& line1, std::string const& line2);

	void transport_state_changed ();
	void record_state_changed ();

	void sysex_write (MidiByteArray const& body);

	void send_device_inquiry ();
	void handle_midi_sysex (MIDI::Parser&, MIDI::byte*, size_t);
};

} /* namespace */

#endif /* __ardour_minilab3_h__ */
