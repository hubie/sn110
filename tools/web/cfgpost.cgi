#!/bin/sh
# cfgpost.cgi — POST handler for the web config page.
#
# Written for the SN110's own shell (Strand "uClinux command shell"), which
# has no $(...), [ ], subshells or variables; it does support
# "if exists FILE command" and "command &".
#
# cgi_config reads the form, writes the full /etc/220node.cfg (Strand's keys
# and ours), regenerates /etc/ifup-eth0, prints the response page, and asks
# the DMX daemon to restart so the new settings take effect (/etc/rc restarts
# it within 10 s). It also creates two flags for this script:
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
# Re-apply the network settings (only if they changed) after the response
# has been sent. Restarting eth0 interrupts every connection to the node.
if exists /tmp/cfgnet.chg /bin/sh /etc/ifupdly.sh &
