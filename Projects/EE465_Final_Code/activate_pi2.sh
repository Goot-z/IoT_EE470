#!/bin/bash
# Run only on Pi #2, after the Ethernet cable connects both powered Pis.
# Launch using systemd-run so a remote-shell disconnect cannot interrupt it.
set -euo pipefail

# Configure the WLAN country separately. raspi-config can require a desktop bus.
nmcli radio wifi on

# Save startup behavior for the bridge and both member interfaces.
nmcli connection modify br0 connection.autoconnect yes connection.autoconnect-ports 1
nmcli connection modify br0-eth0 connection.autoconnect yes
nmcli connection modify br0-ap connection.autoconnect yes

# Activating a bridge port also activates its bridge controller.
nmcli connection up br0-ap

# A missing Ethernet link must not prevent the SSID from broadcasting.
if ! nmcli --wait 20 connection up br0-eth0; then
    printf '%s\n' 'Ethernet uplink is unavailable; the access point remains active.'
fi
