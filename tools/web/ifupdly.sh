#!/bin/sh
# ifupdly.sh — re-run /etc/ifup-eth0 after a short delay.
#
# Started in the background by cfgpost.cgi when the network settings changed.
# ifup-eth0 takes eth0 down, so running it before the HTTP response is sent
# would drop the connection.
sleep 2
/bin/sh /etc/ifup-eth0
rm /tmp/cfgnet.chg
