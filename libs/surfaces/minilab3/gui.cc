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

#include "pbd/compose.h"
#include "pbd/unwind.h"

#include "gtkmm2ext/gui_thread.h"

#include "minilab3.h"
#include "gui.h"

#include "pbd/i18n.h"

using namespace ArdourSurface;

void*
MiniLab3::get_gui () const
{
	if (!_gui) {
		const_cast<MiniLab3*> (this)->build_gui ();
	}
	static_cast<Gtk::VBox*> (_gui)->show_all ();
	return _gui;
}

void
MiniLab3::tear_down_gui ()
{
	if (_gui) {
		Gtk::Widget* w = _gui->get_parent ();
		if (w) {
			w->hide ();
			delete w;
		}
	}
	delete _gui;
	_gui = nullptr;
}

void
MiniLab3::build_gui ()
{
	_gui = new MiniLab3GUI (*this);
}

/* order must match MiniLab3::EncoderMode */
static const char* encoder_mode_names[] = {
	N_("Bank tracks"),
	N_("Move playhead by bar"),
	N_("Jump between markers"),
};

/* order must match MiniLab3::PadMode */
static const char* pad_mode_names[] = {
	N_("Mute"),
	N_("Solo"),
	N_("Record-arm"),
	N_("Select"),
};

MiniLab3GUI::MiniLab3GUI (MiniLab3& ml3)
	: _ml3 (ml3)
	, _table (8, 2)
	, _tap_tempo_banks (_("Tap Tempo (Shift + Pad 8) steps the bank by 8 tracks"))
	, _soft_takeover (_("Soft takeover: faders and knobs only take effect once they reach the current value"))
	, _press_cycles (_("Pressing the encoder switches to the next mode"))
	, _double_tap (_("Double-tap the encoder to switch pad mode"))
	, _pad_colors (_("Show track colours on pads"))
	, _ignore_change (false)
{
	set_border_width (12);

	_table.set_row_spacings (4);
	_table.set_col_spacings (6);

	Gtk::Label* l = Gtk::manage (new Gtk::Label);
	l->set_markup (string_compose ("<span weight=\"bold\">%1</span>", _("Main encoder:")));
	l->set_alignment (1.0, 0.5);

	for (auto n : encoder_mode_names) {
		_encoder_combo.append_text (_(n));
	}
	_encoder_combo.set_active ((int) _ml3.encoder_mode ());
	_encoder_combo.signal_changed ().connect (sigc::mem_fun (*this, &MiniLab3GUI::encoder_mode_changed));

	_encoder_help.set_alignment (0.0, 0.5);

	_table.attach (*l, 0, 1, 0, 1, Gtk::FILL, Gtk::AttachOptions (0));
	_table.attach (_encoder_combo, 1, 2, 0, 1, Gtk::FILL, Gtk::AttachOptions (0));
	_table.attach (_encoder_help, 1, 2, 1, 2, Gtk::FILL, Gtk::AttachOptions (0));

	_press_cycles.set_active (_ml3.encoder_press_cycles ());
	_press_cycles.signal_toggled ().connect (sigc::mem_fun (*this, &MiniLab3GUI::press_cycles_toggled));
	_table.attach (_press_cycles, 1, 2, 2, 3, Gtk::FILL, Gtk::AttachOptions (0), 0, 4);

	_double_tap.set_active (_ml3.encoder_double_tap ());
	_double_tap.signal_toggled ().connect (sigc::mem_fun (*this, &MiniLab3GUI::double_tap_toggled));
	_table.attach (_double_tap, 1, 2, 3, 4, Gtk::FILL, Gtk::AttachOptions (0));

	_tap_tempo_banks.set_active (_ml3.tap_tempo_banks ());
	_tap_tempo_banks.signal_toggled ().connect (sigc::mem_fun (*this, &MiniLab3GUI::tap_tempo_banks_toggled));
	_table.attach (_tap_tempo_banks, 1, 2, 4, 5, Gtk::FILL, Gtk::AttachOptions (0), 0, 8);

	_soft_takeover.set_active (_ml3.soft_takeover ());
	_soft_takeover.signal_toggled ().connect (sigc::mem_fun (*this, &MiniLab3GUI::soft_takeover_toggled));
	_table.attach (_soft_takeover, 1, 2, 5, 6, Gtk::FILL, Gtk::AttachOptions (0));

	l = Gtk::manage (new Gtk::Label);
	l->set_markup (string_compose ("<span weight=\"bold\">%1</span>", _("Pads:")));
	l->set_alignment (1.0, 0.5);

	for (auto n : pad_mode_names) {
		_pad_combo.append_text (_(n));
	}
	_pad_combo.set_active ((int) _ml3.pad_mode ());
	_pad_combo.signal_changed ().connect (sigc::mem_fun (*this, &MiniLab3GUI::pad_mode_changed));

	_table.attach (*l, 0, 1, 6, 7, Gtk::FILL, Gtk::AttachOptions (0), 0, 8);
	_table.attach (_pad_combo, 1, 2, 6, 7, Gtk::FILL, Gtk::AttachOptions (0), 0, 8);

	_pad_colors.set_active (_ml3.pad_track_colors ());
	_pad_colors.signal_toggled ().connect (sigc::mem_fun (*this, &MiniLab3GUI::pad_colors_toggled));
	_table.attach (_pad_colors, 1, 2, 7, 8, Gtk::FILL, Gtk::AttachOptions (0));

	_ml3.PadModeChanged.connect (_pad_mode_connection, invalidator (*this), std::bind (&MiniLab3GUI::surface_pad_mode_changed, this), gui_context ());

	/* follow mode changes made on the keyboard */
	_ml3.EncoderModeChanged.connect (_mode_connection, invalidator (*this), std::bind (&MiniLab3GUI::surface_mode_changed, this), gui_context ());

	pack_start (_table, false, false);

	update_help ();
}

void
MiniLab3GUI::surface_mode_changed ()
{
	PBD::Unwinder<bool> uw (_ignore_change, true);
	_encoder_combo.set_active ((int) _ml3.encoder_mode ());
	update_help ();
}

void
MiniLab3GUI::surface_pad_mode_changed ()
{
	PBD::Unwinder<bool> uw (_ignore_change, true);
	_pad_combo.set_active ((int) _ml3.pad_mode ());
}

void
MiniLab3GUI::pad_mode_changed ()
{
	if (_ignore_change) {
		return;
	}
	int const row = _pad_combo.get_active_row_number ();
	if (row >= 0) {
		_ml3.set_pad_mode (MiniLab3::PadMode (row));
	}
}

void
MiniLab3GUI::pad_colors_toggled ()
{
	_ml3.set_pad_track_colors (_pad_colors.get_active ());
}

void
MiniLab3GUI::double_tap_toggled ()
{
	_ml3.set_encoder_double_tap (_double_tap.get_active ());
}

void
MiniLab3GUI::press_cycles_toggled ()
{
	_ml3.set_encoder_press_cycles (_press_cycles.get_active ());
	update_help ();
}

void
MiniLab3GUI::encoder_mode_changed ()
{
	if (_ignore_change) {
		return;
	}
	int const row = _encoder_combo.get_active_row_number ();
	if (row < 0) {
		return;
	}
	_ml3.set_encoder_mode (MiniLab3::EncoderMode (row));
	update_help ();
}

void
MiniLab3GUI::tap_tempo_banks_toggled ()
{
	_ml3.set_tap_tempo_banks (_tap_tempo_banks.get_active ());
}

void
MiniLab3GUI::soft_takeover_toggled ()
{
	_ml3.set_soft_takeover (_soft_takeover.get_active ());
}

void
MiniLab3GUI::update_help ()
{
	std::string turn;
	std::string press;

	switch (_ml3.encoder_mode ()) {
	case MiniLab3::EncoderBank:
		turn  = _("move the 8-track bank");
		press = _("record-arm the first track of the bank");
		break;
	case MiniLab3::EncoderPlayhead:
		turn  = _("move the playhead one bar");
		press = _("go to session start");
		break;
	case MiniLab3::EncoderMarkers:
		turn  = _("jump to previous/next marker");
		press = _("go to session start");
		break;
	}

	if (_ml3.encoder_press_cycles ()) {
		press = _("switch to the next mode");
	}

	_encoder_help.set_markup (string_compose (
		"<small>%1\n%2\n%3</small>",
		string_compose (_("Turn: %1"), turn),
		string_compose (_("Press: %1"), press),
		_("Shift+Turn selects tracks, Shift+Press arms the selected track.")));
}
