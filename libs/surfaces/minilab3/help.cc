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

/* User documentation shown by the "Help" button in
 * Preferences > Control Surfaces. Pango markup: escape &, < and >.
 */

#include "minilab3.h"

#include "pbd/i18n.h"

using namespace ArdourSurface;

std::string
MiniLab3::help_markup () const
{
	return _(
"<big><b>Arturia MiniLab 3 (DAW mode)</b></big>\n"
"\n"
"This driver uses the MiniLab 3's own DAW-mode protocol. Ardour can show text on the keyboard's display "
"and light the pads to match each track's state.\n"
"\n"
"It is different from the \"MiniLab 3\" <i>Generic MIDI</i> binding map that ships with Ardour. That map "
"only assigns the keyboard's normal knob and fader messages to Ardour controls. Use one or the other, not both.\n"
"\n"
"<big><b>Getting started</b></big>\n"
"\n"
"1. Enable <b>MiniLab 3 (DAW mode)</b> under <i>Preferences &gt; Control Surfaces</i>.\n"
"2. On the keyboard, press <b>Shift + Pad 3</b> until the display reads <b>DAW</b>.\n"
"3. Ardour connects to the keyboard's <b>MIDI</b> port automatically "
"(named \"Minilab3 MIDI\" or \"Minilab3: MIDI\", depending on the system). "
"The DIN THRU, MCU/HUI and ALV ports are not used.\n"
"\n"
"The display shows <tt>Ardour / Stopped</tt> once the driver is talking to the keyboard. If it does not, see "
"<i>Troubleshooting</i> below.\n"
"\n"
"<big><b>The track bank</b></big>\n"
"\n"
"The controls work on a <i>bank</i> of 8 consecutive tracks. The bank includes audio and MIDI tracks and busses, "
"in editor order. Hidden tracks and the Master and Monitor busses are skipped. The bank starts at the first track. "
"It follows the editor when tracks are added, removed or reordered.\n"
"\n"
"The bank also <b>follows the selected track</b>. When a track outside the bank is selected, by Shift + turn "
"or in the editor, the bank moves just far enough to include it.\n"
"\n"
"The bank never moves past the point where the last track is on fader 4. With 4 tracks or fewer it doesn't move at all.\n"
"\n"
"<b>Faders 1-4</b>: volume of tracks 1-4 of the bank.\n"
"<b>Knobs 1-8</b>: pan of tracks 1-8 of the bank (clockwise pans right).\n"
"<b>Pads 1-8</b>: toggle mute of tracks 1-8 of the bank.\n"
"\n"
"<b>Pad lights</b>: <span foreground=\"#d33\">red</span> is muted, <span foreground=\"#3a3\">green</span> is "
"not muted, and off means no track is on that pad. The lights follow mute changes made anywhere: the pad, "
"the mouse, another surface or automation.\n"
"\n"
"<big><b>Main encoder</b></big>\n"
"\n"
"What turning and pressing the main encoder do depends on <i>Main encoder</i> in the Settings window:\n"
"\n"
"<b>Bank tracks</b> (default)\n"
"    Turn: move the bank one track left or right. It stops when the last track is on fader 4. "
"With 4 tracks or fewer, turning only shows the bank on the display.\n"
"    Press: toggle record-arm on the first track of the bank.\n"
"<b>Move playhead by bar</b>\n"
"    Turn: move the playhead one bar per click.\n"
"    Press: go to the session start.\n"
"<b>Jump between markers</b>\n"
"    Turn: jump to the previous or next marker.\n"
"    Press: go to the session start.\n"
"\n"
"These work the same in every mode:\n"
"<b>Shift + turn</b>: select the previous or next track. The bank follows it.\n"
"<b>Shift + press</b>: toggle record-arm on the selected track.\n"
"\n"
"<big><b>Transport Pad Bank</b></big>\n"
"\n"
"Hold <b>Shift + Pad 2</b> for about two seconds to switch the pads to the keyboard's Transport Pad Bank, "
"and again to switch back. In this bank the pads are:\n"
"\n"
"<b>Loop</b>: toggle loop playback.\n"
"<b>Stop</b>: stop the transport.\n"
"<b>Play</b>: start the transport.\n"
"<b>Record</b>: toggle the session's global record-enable.\n"
"<b>Tap Tempo</b>: does nothing by default, because Ardour has no tap tempo. With <i>Tap Tempo pad steps the bank "
"by 8 tracks</i> enabled in Settings, it moves the bank 8 tracks on, but no further than the last 4 tracks. "
"From the last tracks it goes back to the first. This keeps banking available when the encoder moves the playhead or jumps between markers.\n"
"\n"
"The <b>Hold</b> button lights green while the transport is rolling and red while it is stopped.\n"
"\n"
"<big><b>Soft takeover</b></big>\n"
"\n"
"Faders and knobs send absolute positions. After you change bank, or move a parameter with the mouse, the "
"hardware no longer matches Ardour. Without protection, the parameter would jump as soon as you touched the "
"control.\n"
"\n"
"With <i>Soft takeover</i> enabled (the default), a fader or knob is ignored until it reaches the "
"parameter's current value. After that it takes control. While it is still catching up, the display shows the current "
"value with a hint:\n"
"\n"
"<tt>&gt;&gt;</tt>  push the fader up, or turn the knob clockwise.\n"
"<tt>&lt;&lt;</tt>  pull the fader down, or turn the knob counter-clockwise.\n"
"\n"
"For example, <tt>&gt;&gt; Vol -6.0 dB</tt> means the track is at -6 dB and the fader is below it.\n"
"\n"
"<big><b>The display</b></big>\n"
"\n"
"<tt>Ardour / Stopped | Playing | Recording</tt>: transport state.\n"
"<tt>&lt;track&gt; / Vol -3.0 dB</tt>, <tt>Pan 20L</tt>, <tt>Pan C</tt>: a fader or knob was moved.\n"
"<tt>Tracks 3-10 / &lt;track&gt;</tt>: the bank changed. Line 2 is the first track of the bank.\n"
"<tt>Selected / &lt;track&gt;</tt>: the selected track changed.\n"
"<tt>&lt;track&gt; / Muted | Unmuted</tt>: a mute pad was pressed.\n"
"<tt>&lt;track&gt; / Armed | Disarmed</tt>: record-arm was toggled.\n"
"<tt>Ardour / Go to start</tt>: the encoder was pressed in a playhead or marker mode.\n"
"\n"
"<big><b>Settings</b></big>\n"
"\n"
"Click <b>Settings</b> next to the surface in <i>Preferences &gt; Control Surfaces</i>. The settings are saved "
"with the session.\n"
"\n"
"<b>Main encoder</b>: Bank tracks, Move playhead by bar, or Jump between markers.\n"
"<b>Tap Tempo pad steps the bank by 8 tracks</b>: off by default.\n"
"<b>Soft takeover</b>: on by default.\n"
"\n"
"<big><b>Troubleshooting</b></big>\n"
"\n"
"<b>Nothing happens when I move a control.</b> Check that the display reads DAW (Shift + Pad 3). "
"Then open <i>Window &gt; MIDI Connections</i> and check that the keyboard's <b>MIDI</b> capture port is "
"connected to <b>MiniLab 3 in</b>, and <b>MiniLab 3 out</b> to its <b>MIDI</b> playback port.\n"
"\n"
"<b>A fader does nothing.</b> Soft takeover is probably waiting for it. Move it past the value shown on the "
"display, or turn soft takeover off in Settings.\n"
"\n"
"<b>Pads play notes in a synth as well.</b> The keyboard's MIDI port may also be connected to a track's "
"input. Disconnect it there if that's unwanted.\n"
"\n"
"<b>Unplugging the keyboard stops all audio.</b> Some PipeWire versions crash when a USB MIDI device is "
"removed while it's in use. This is a PipeWire problem, not an Ardour one. Quit Ardour before unplugging, or "
"use Ardour's ALSA backend.\n"
	);
}
