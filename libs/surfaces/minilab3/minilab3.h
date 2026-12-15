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

#include "pbd/property_basics.h"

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
	class Stripable;
}

namespace ArdourSurface {

class MiniLab3GUI;

/* Arturia MiniLab 3 "DAW mode" control surface.
 *
 * Protocol reverse-engineered from the DAW integration scripts bundled
 * with Arturia's MIDI Control Center; see
 * https://gist.github.com/Janiczek/04a87c2534b9d1435a1d8159c742d260
 *
 * All SysEx messages share the Arturia header below. The commands used
 * here (init, pad/button RGB, and the two text-display variants) are
 * the ones documented in that gist.
 *
 * DAW mode is entered on the hardware itself via Shift+Pad3 until the
 * display reads "DAW" (confirmed against the MiniLab 3 manual and
 * verified on real hardware).
 *
 * The CC/note numbers used for faders, knobs, the main encoder, Shift,
 * and the pads below come from Arturia's own FL Studio DAW-integration
 * script (MiniLab3Process.py / MiniLab3Plugin.py), cross-checked
 * against the Live DAW Integration Guide, and confirmed live. All are
 * delivered on MIDI channel 1 (status 0xB0) except the pads, which are
 * Note On/Off on channel 10 (the General MIDI drum channel).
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

	void stripable_selection_changed ();

	/* What the main encoder does when turned / pressed without Shift.
	 * Shift+turn (track select) and Shift+press (arm selected track)
	 * are the same in every mode.
	 */
	enum EncoderMode {
		EncoderBank,     /* turn: move the 8-track bank; press: rec-arm first strip of the bank */
		EncoderPlayhead, /* turn: move the playhead by one bar; press: go to session start */
		EncoderMarkers,  /* turn: previous/next marker; press: go to session start */
	};

	EncoderMode encoder_mode () const { return _encoder_mode; }
	void set_encoder_mode (EncoderMode);

	/* Emitted (from the surface thread) when the encoder mode changes,
	 * so the settings window can follow changes made on the keyboard.
	 */
	PBD::Signal<void()> EncoderModeChanged;

	/* When true, pressing the main encoder (without Shift) switches to
	 * the next encoder mode instead of doing the mode's press action.
	 */
	bool encoder_press_cycles () const { return _encoder_press_cycles; }
	void set_encoder_press_cycles (bool yn) { _encoder_press_cycles = yn; }

	/* When true, the Tap Tempo pad (Shift + Pad 8) steps the
	 * 8-track bank forward, wrapping back to the first track.
	 */
	bool tap_tempo_banks () const { return _tap_tempo_banks; }
	void set_tap_tempo_banks (bool yn) { _tap_tempo_banks = yn; }

	/* Soft takeover: ignore a fader/knob until it reaches the current
	 * value of the parameter it controls, so it never makes it jump.
	 */
	/* What pads 1-8 do to the 8 tracks of the bank, and what their
	 * lights show.
	 */
	enum PadMode {
		PadMute,
		PadSolo,
		PadRecArm,
		PadSelect,
	};

	PadMode pad_mode () const { return _pad_mode; }
	void set_pad_mode (PadMode);

	/* Emitted when the pad mode changes, so the settings window can
	 * follow changes made on the keyboard (double tap of the encoder).
	 */
	PBD::Signal<void()> PadModeChanged;

	/* When true, two pushes of the encoder within DOUBLE_TAP_MS switch
	 * pad mode, and a single push acts once that time has passed
	 * without a second one. When false (the default), a push acts
	 * immediately and pad mode can only be changed in Settings.
	 *
	 * (A double tap rather than a long press, because the keyboard
	 * often delivers the release of the encoder late, sometimes only
	 * with the next message, so press length can't be measured.)
	 *
	 * Off by default because the two-push window is itself a race: the
	 * single-push action is deliberately delayed by DOUBLE_TAP_MS to see
	 * whether a second push follows, so every single push pays that
	 * latency, and a second push that arrives just after the window
	 * closes is silently dropped as two separate single-pushes instead
	 * of being read as a double-tap. Shift can't be used to pick between
	 * the two actions instead: the keyboard remaps the encoder's Shift
	 * press to a different CC entirely (CCArmSelectedTrack) rather than
	 * sending CCEncoderPress with Shift held. Kept here, rather than
	 * removed, as a ready-made (if imperfect) hook for anyone who later
	 * wants to overload the press with more than one meaning.
	 */
	bool encoder_double_tap () const { return _encoder_double_tap; }
	void set_encoder_double_tap (bool yn) { _encoder_double_tap = yn; }

	/* Light pads in their track's colour (dimmed while the pad's state
	 * is off) instead of plain white.
	 */
	bool pad_track_colors () const { return _pad_track_colors; }
	void set_pad_track_colors (bool);

	bool soft_takeover () const { return _soft_takeover; }
	void set_soft_takeover (bool yn);

	bool has_editor () const { return true; }
	void* get_gui () const;
	void tear_down_gui ();

	std::string help_markup () const;

	XMLNode& get_state () const;
	int set_state (const XMLNode&, int version);

  private:
	/* Arturia USB vendor ID, and the MiniLab 3's product ID -- both
	 * confirmed via `ioreg -p IOUSB -l` against real hardware
	 * (idVendor=7285, idProduct=8715).
	 */
	enum {
		ARTURIA_VID           = 0x1c75,
		ARTURIA_MINILAB3_PID  = 0x220b,
	};

	/* MIDI universal device inquiry identity reply fields (Family ID /
	 * Family Member ID, each low byte then high byte), confirmed via
	 * send_device_inquiry() / handle_midi_sysex() against real hardware.
	 */
	enum {
		MINILAB3_FAMILY_LO = 0x02,
		MINILAB3_FAMILY_HI = 0x00,
		MINILAB3_MEMBER_LO = 0x04,
		MINILAB3_MEMBER_HI = 0x04,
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
	void connect_session_signals ();

	void send_init_sequence ();
	void send_daw_disconnect ();
	void set_pad_color (PadID id, uint8_t r, uint8_t g, uint8_t b);
	void display_text (std::string const& line1, std::string const& line2);

	void transport_state_changed ();
	void record_state_changed ();
	void show_control_value (std::string const& strip_name, bool is_pan, double value, int pickup_dir = 0);

	void sysex_write (MidiByteArray const& body);

	void send_device_inquiry ();
	void handle_midi_sysex (MIDI::Parser&, MIDI::byte*, size_t);

	/* Control Change numbers, channel 1 (status 0xB0). From Arturia's FL
	 * Studio DAW-integration script.
	 */
	enum ControllerID {
		CCShift      = 27,
		CCEncoder    = 28,
		CCEncoderSW  = 29,
		CCFader1     = 14,
		CCFader2     = 15,
		CCFader3     = 30,
		CCFader4     = 31,
		CCKnob1      = 86,
		CCKnob2      = 87,
		CCKnob3      = 89,
		CCKnob4      = 90,
		CCKnob5      = 110,
		CCKnob6      = 111,
		CCKnob7      = 116,
		CCKnob8      = 117,

		/* Confirmed on real hardware: Shift + Press main encoder sends
		 * this CC (127 on press, 0 on release), distinct from
		 * CCEncoderSW (29), which only carries the plain click and the
		 * shift-held relative rotation used for track browsing.
		 */
		CCArmSelectedTrack = 119,

		/* Confirmed on real hardware with timestamped aseqdump
		 * captures: the plain, unshifted press of the main encoder sends
		 * this CC with value 0 on push and 127 on release (inverted
		 * compared to most buttons). The keyboard also sends a lone 127
		 * ("up") with no push before it, e.g. the first time after DAW
		 * mode connects, which must be ignored.
		 */
		CCEncoderPress = 118,

		/* Sent by Shift + Pads 4-8 (Loop, Stop, Play, Record, Tap
		 * Tempo), per the MiniLab 3 manual (v1.0.5, sections 4.1 and
		 * 6.1.1) and confirmed with aseqdump. Shift + Pads 1-3 and
		 * Shift + Hold/Octave are handled inside the keyboard and send
		 * nothing usable. Since firmware 1.1 a dedicated "Transport"
		 * pad bank (hold Shift + Pad 2) reportedly sends the same CCs
		 * without Shift.
		 */
		CCLoop       = 105,
		CCStop       = 106,
		CCPlay       = 107,
		CCRecord     = 108,
		CCTapTempo   = 109,
	};

	/* Pad Note On/Off numbers, channel 10. Confirmed on real hardware:
	 * the physical Pad Bank A/B switch does not change the note numbers
	 * or channel sent in DAW mode -- both banks send the same 8 notes
	 * below, so there is only one base to track.
	 */
	static const int PAD_NOTE_BASE = 36;

	void connect_to_port_parser (MIDI::Port&);
	void handle_cc1 (MIDI::Parser&, MIDI::EventTwoBytes*);
	void handle_pad_note_on (MIDI::Parser&, MIDI::EventTwoBytes*);

	bool shift_held;
	EncoderMode _encoder_mode;
	bool _tap_tempo_banks;
	bool _soft_takeover;
	bool _encoder_press_cycles;
	PadMode _pad_mode;
	bool _pad_track_colors;
	bool _encoder_double_tap;
	mutable MiniLab3GUI* _gui;
	void build_gui ();
	uint32_t bank_start;
	std::shared_ptr<ARDOUR::Stripable> strips[8];
	PBD::ScopedConnectionList strip_connections;

	/* Soft-takeover state for the 4 faders (0-3) and 8 knobs (4-11). */
	enum { NUM_ABS_CONTROLS = 12 };
	struct Pickup {
		bool   engaged;   /* control is tracking the parameter */
		double last_hw;   /* last position the hardware reported, 0..1, < 0 if unknown */
		double last_set;  /* interface value we last wrote, 0..1 */
	};
	Pickup pickup[NUM_ABS_CONTROLS];
	void reset_pickup ();
	bool pickup_allows (int idx, double hw, double current);

	void switch_bank (uint32_t base);
	void refill_bank ();
	uint32_t route_count () const;
	uint32_t max_bank_start () const;
	void follow_selection ();
	void presentation_info_changed (PBD::PropertyChange const&);
	void show_bank ();
	void update_pad (int n);
	std::shared_ptr<ARDOUR::AutomationControl> pad_control (int n) const;
	void update_all_pads ();

	/* The keyboard resets host-set pad colours to white on a pad bank
	 * or mode change (including leaving its Shift layer), sometimes
	 * just after it reports the change; repaint a little later.
	 */
	sigc::connection pad_repaint_connection;

	/* The keyboard also resets the pads to white when Shift is
	 * physically released, but its Shift messages often arrive early or
	 * late, so that moment can't be caught. Repaint the pads every
	 * PAD_REFRESH_MS while the device is in use instead.
	 */
	enum { PAD_REFRESH_MS = 1000 };
	sigc::connection pad_refresh_connection;
	bool pad_refresh ();
	void schedule_pad_repaint (unsigned int ms);
	bool delayed_pad_repaint ();
	void show_toggle (std::shared_ptr<ARDOUR::Stripable>, std::string const& on, std::string const& off, bool state);
	void encoder_turned (int delta);

	/* Show where the playhead landed after a jump the surface asked
	 * for. The locate happens asynchronously, so remember what kind of
	 * jump was requested and report it when Session::Located fires.
	 */
	enum LocateFeedback {
		LocateNone,
		LocatePlayhead,
		LocateMarker,
	};
	LocateFeedback pending_locate;
	int64_t        pending_locate_time; /* g_get_monotonic_time() of the request */
	void request_locate_feedback (LocateFeedback);
	void located ();
	std::string bar_text (samplepos_t) const;
	void encoder_pressed ();

	/* Double-tapping the encoder (two pushes within DOUBLE_TAP_MS)
	 * switches pad mode; a single push runs encoder_pressed() once the
	 * time has passed without a second push.
	 */
	enum { DOUBLE_TAP_MS = 350 };
	sigc::connection single_tap_connection;
	bool encoder_single_tap_timeout ();
	void cycle_pad_mode ();
	void next_bank_page ();
	void select_adjacent_track (int delta);
	int note_to_pad_index (int note_number) const;
};

} /* namespace */

#endif /* __ardour_minilab3_h__ */
