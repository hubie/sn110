#!/bin/sh
# cfgpost.cgi — POST handler for the web config page.
#
# Written for the SN110's own shell (Strand "uClinux command shell"), which
# has no $(...), [ ], subshells or variables; it does support
# "if exists FILE command" and "command &".
#
# cgi_config reads the form, writes the full /etc/220node.cfg (Strand's keys
# and ours), regenerates /etc/ifup-eth0 and prints the response page. The DMX
# daemon is restarted at the end of this script ("cgi_config restart"; /etc/rc
# starts it again within 10 s). cgi_config also creates two flags:
#   /tmp/cfgsave.ok   the save worked and the file fits the flash sector
#   /tmp/cfgnet.chg   the network settings changed
/cgi-bin/cgi_config
#
# Disable DMX ports while flash is being updated
/usr/bin/dmxtst /dev/dmx0 silentoff
/usr/bin/dmxtst /dev/dmx1 silentoff
#
# Save the config to flash so it survives a reboot
if exists /tmp/cfgsave.ok /sbin/nodecfg put /etc/220node.cfg
if exists /tmp/cfgsave.ok rm /tmp/cfgsave.ok
#
# Now restart the DMX daemon so the new settings take effect. This must come
# after the silentoff lines above: a daemon restarted earlier configures the
# ports first, and silentoff then switches them off again (found 2026-12-09:
# after any save, DMX output stopped until the next reboot).
/cgi-bin/cgi_config restart
#
# Re-apply the network settings (only if they changed) after the response
# has been sent. Restarting eth0 interrupts every connection to the node.
if exists /tmp/cfgnet.chg /bin/sh /etc/ifupdly.sh &
