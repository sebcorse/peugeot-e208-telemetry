# Server side

What the box needs on your side, as examples to adapt. Only the first part is required.

## Reports and updates

The box talks to one HTTPS server, with a Let's Encrypt certificate, for two things: its reports and its updates.

| File | |
|---|---|
| [nginx/e2008.conf](nginx/e2008.conf) | A public server for the box alone: the webhook that receives its reports, its updates, and a 404 for everything else. The rest of Home Assistant stays out of reach |
| [nginx/e2008-updates.conf](nginx/e2008-updates.conf) | The updates, included by the file above, or by the reverse proxy you already have |
| [nginx/e2008-updates-lan.conf](nginx/e2008-updates-lan.conf) | Updates over the home Wi-Fi, only for that option |

**You have no reverse proxy yet:** you need a name that points to your home, ports 443 and 80 forwarded to this machine
(80 is for the certificate), and a certificate: `certbot certonly --nginx -d box.example.org`. Then install the first two
files as described at the top of each.

**Home Assistant is already reachable over HTTPS:** its webhook works as it is. Only include `nginx/e2008-updates.conf` in
the server block of that name.

The addresses contain secrets: the webhook id, the token of the updates. Keep both files readable by root only. The example
keeps them out of its log, whose lines (time, status, size) are enough to see the box come and go.

How the reports are received: [docs/home-assistant.md](../docs/home-assistant.md). How a version is published:
[docs/updates.md](../docs/updates.md).

## Roads

Optional. [OSRM](https://project-osrm.org/) puts the points of a trip on the roads, for the
[trips card](../docs/home-assistant.md#trips-on-the-roads). It runs in Docker on the machine of Home Assistant, listens
on 127.0.0.1 only, and works without the Internet once its data is ready: your positions go nowhere.

```
cd server/osrm
./prepare.sh https://download.geofabrik.de/europe/monaco-latest.osm.pbf
```

Take the address of your own region on [download.geofabrik.de](https://download.geofabrik.de/), as small as possible: the
memory and the time grow with it. A small region is ready in less than a minute. A big one needs more than the two limits
set here: `MEMORY=16g ./prepare.sh <address>` for the preparation (3 GB by default), `mem_limit` in `compose.yaml` for the
server (512 MB). Run `./prepare.sh` again, without an address, when a new road is missing.

To check it, with two points of your region (longitude first):

```
curl "http://127.0.0.1:5005/route/v1/driving/7.4189,43.7315;7.4262,43.7403?overview=false"
```

The answer begins with `{"code":"Ok"`.

Map data © [OpenStreetMap](https://www.openstreetmap.org/copyright) contributors.
