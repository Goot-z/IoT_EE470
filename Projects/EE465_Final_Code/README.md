# EE465 Final Lab Code

- `network_monitor.py`: final corrected traffic monitor used on both Pis.
- `activate_pi2.sh`: final Pi #2 bridge/access-point activation script.

## Run the monitor on each Pi

Install Python 3 and TShark, then run from this folder:

```bash
sudo python3 network_monitor.py -i eth0
```

Each Pi keeps independent counters and creates its own CSV log. Stop with Ctrl+C.

## Activate Pi #2 when needed

This uses the existing `br0`, `br0-eth0`, and `br0-ap` NetworkManager profiles configured during the lab. Activation changes Pi #2's Wi-Fi role; use the intended Ethernet Internet path and a working management connection.

```bash
sudo systemd-run --unit=ee465-pi2-activate --collect \
  /bin/bash "$PWD/activate_pi2.sh"
```

## Send one HTTP test request

Run on the Windows wireless client connected to the lab access point:

```powershell
curl.exe -q -4 --http1.1 --noproxy "*" --no-location --max-time 15 -sS -o NUL "http://sonoma.edu/"
```
