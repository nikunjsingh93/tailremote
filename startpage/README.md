# Start page

One page with a button for every TailRemote device on your network, so that you do not have to remember addresses.
It runs as a small container (about 30 MB of memory) on a computer that is always on.

- Devices that run TailRemote show up by themselves, and stay on the page, greyed out, when they are off.
- A click opens the device in a new tab. The browser connects to it directly, so the page adds no delay.
- **Edit** renames, reorders and hides devices, changes their icon, and adds one by hand.

## Running it

On Linux with Docker, from this folder:

```sh
mkdir -p data
docker compose up -d --build
```

Then open `http://<that computer>:7440`. On Android, use its IP address: `.local` names often do not open there.

The list is kept in `data/devices.json`. The container runs as user 1000, which must be able to write to `data`.
To update, get the new files and run the last command again. To remove it: `docker compose down`.

It uses Docker's host network, because devices announce themselves by multicast. The port is `PORT` in `compose.yaml`.
If a firewall is on, allow that port from your own network.

## Safety

The page never sees or stores access codes. A device asks for its own code the first time a browser opens it.
There is no login, so anyone on your network can see and edit the list, but not control a device.
Keep it on your home network or VPN.

A device's address is changed automatically only when the old one no longer answers, so that nothing else on the
network can easily take over its name.

## Tests

`python3 test_server.py`, on Linux.
