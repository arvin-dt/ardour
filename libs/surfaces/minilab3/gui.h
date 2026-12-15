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

#ifndef __ardour_minilab3_gui_h__
#define __ardour_minilab3_gui_h__

#include <ytkmm/box.h>
#include <ytkmm/checkbutton.h>
#include <ytkmm/comboboxtext.h>
#include <ytkmm/label.h>
#include <ytkmm/table.h>

#include "pbd/signals.h"

namespace ArdourSurface {

class MiniLab3;

class MiniLab3GUI : public Gtk::VBox
{
  public:
	MiniLab3GUI (MiniLab3&);

  private:
	MiniLab3&           _ml3;
	Gtk::Table          _table;
	Gtk::ComboBoxText   _encoder_combo;
	Gtk::Label          _encoder_help;
	Gtk::CheckButton    _tap_tempo_banks;
	Gtk::CheckButton    _soft_takeover;
	Gtk::CheckButton    _press_cycles;
	Gtk::CheckButton    _double_tap;
	Gtk::ComboBoxText   _pad_combo;
	Gtk::CheckButton    _pad_colors;
	bool                _ignore_change;

	PBD::ScopedConnection _mode_connection;
	PBD::ScopedConnection _pad_mode_connection;
	void surface_pad_mode_changed ();

	void encoder_mode_changed ();
	void update_help ();
	void tap_tempo_banks_toggled ();
	void soft_takeover_toggled ();
	void press_cycles_toggled ();
	void double_tap_toggled ();
	void pad_mode_changed ();
	void pad_colors_toggled ();
	void surface_mode_changed ();
};

} /* namespace */

#endif /* __ardour_minilab3_gui_h__ */
