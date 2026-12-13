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

#include "pbd/error.h"

#include "control_protocol/control_protocol.h"
#include "minilab3.h"

using namespace ARDOUR;
using namespace PBD;
using namespace ArdourSurface;

static ControlProtocol*
new_minilab3 (Session* s, std::string const&)
{
	MiniLab3* ml3 = nullptr;

	try {
		ml3 = new MiniLab3 (*s);
	} catch (std::exception& e) {
		error << "Error instantiating MiniLab 3 support: " << e.what () << endmsg;
		delete ml3;
		ml3 = nullptr;
	}

	return ml3;
}

static void
delete_minilab3 (ControlProtocol* cp)
{
	try {
		delete cp;
	} catch (std::exception& e) {
		std::cout << "Exception caught trying to finalize MiniLab 3 support: " << e.what () << std::endl;
	}
}

static bool
probe_minilab3_midi_protocol ()
{
	std::string i, o;
	return MiniLab3::probe (i, o);
}

static std::map<std::string, std::vector<std::string>>
enumerate_minilab3 ()
{
	/* Ardour ships a factory Generic MIDI CC-binding map also named
	 * "MiniLab 3" (share/midi_maps/Arturia_MiniLab_3.map), which also
	 * enumerates under "Arturia" -- giving this surface a distinct leaf
	 * name here avoids two identical-looking, functionally different
	 * "MiniLab 3" entries in Preferences > Control Surfaces.
	 */
	return { { "Arturia", { "MiniLab 3 (native)" } } };
}

static ControlProtocolDescriptor minilab3_descriptor = {
	/* name       */ "Arturia MiniLab 3",
	/* id         */ "uri://ardour.org/surfaces/minilab3:0",
	/* module     */ 0,
	/* available  */ 0,
	/* probe_port */ probe_minilab3_midi_protocol,
	/* match usb  */ 0, /* PID not yet confirmed; see minilab3.h */
	/* initialize */ new_minilab3,
	/* destroy    */ delete_minilab3,
	/* enumerate  */ enumerate_minilab3,
};

extern "C" ARDOURSURFACE_API ControlProtocolDescriptor* protocol_descriptor () { return &minilab3_descriptor; }
