# Updates over the air

Once in the car, the box is not opened again. It is asleep most of the time, so nothing can be pushed to it: after each
report, it asks your server whether a newer version is waiting, and installs it.

```mermaid
sequenceDiagram
    participant B as Box
    participant S as Your server
    B->>S: report (webhook)
    B->>S: GET .../manifest.json
    S-->>B: version, size, SHA-256
    Note over B: newer than mine?<br/>cell at 3.6 V or more?
    loop 64 KB at a time
        B->>S: GET .../e2008-0.3.19.bin
    end
    Note over B: size and SHA-256 right:<br/>restart into it, on trial
    B->>S: a report from the new version
    Note over B: confirmed
```

An image of about 480 KB takes a minute or two over 4G. If the network fails on the way, the box waits for it and asks for
what is missing only, for up to six minutes. After that it gives up, and a later report starts the download afresh.

## If the new version is bad

It starts on trial, and only a report that reaches your server confirms it. If it crashes, or ends its first cycle without
sending one, the box restarts into the previous version by itself. It tries the same version three times at most, then
ignores it until a newer one is offered. A try is counted as soon as the download starts: three downloads given up for want
of network also use them up, and the same program must then be offered under a higher number.

So a version that starts and reports is confirmed, whatever else it does wrong. Test on the bench what you are about
to send: the box will not come back for a bug that only shows later.

## Setting up the server

The files live in a folder of your HTTPS server, under an address that contains a long random token. Whoever does not know
it gets a 404.

1. Make the folder, owned by the account you publish with:

   ```
   sudo install -d -o youruser -m 755 /var/www/e2008-ota
   ```

2. Install the nginx example, [server/nginx/e2008-updates.conf](../server/nginx/e2008-updates.conf), with your own token.
   How: [server/README.md](../server/README.md#reports-and-updates).
3. Put the address in `OTA_LTE_URL_PREFIX` (`include/secrets.h`), with its final "/", **before the box goes into the car**.
   A box installed with a wrong address cannot be corrected over the air.
4. Copy `tools/local.env.example` to `tools/local.env` and fill it in: how to reach the server by SSH, and the folder.

**The image is not signed.** The box checks that it comes from your server (certificate), from under your address, whole and
unaltered (SHA-256 of the manifest). It cannot tell whether you are the one who put it there: whoever can write in
this folder decides what runs in the car. Protect that account as such.

## Publishing a version

Change `FW_VERSION` in `include/config.h`: the box only installs a higher number. Then:

```
tools/ota_publish.sh              # builds, copies, checks what the server answers, then offers it
tools/ota_publish.sh --status     # version of the last report, version on offer
tools/ota_publish.sh --clear      # withdraws the offer, once it is installed
```

The script needs `ssh` with a key and, on the server, `curl` and the Mosquitto clients (`mosquitto_pub`, `mosquitto_sub`). It
refuses to replace an image already published under the same number.

The box checks after its next report: within 6 hours, or as soon as the car is started.

`include/secrets.h` is compiled into the image: treat the `.bin` files as secrets too, and never attach one to an issue
or a release.

To try the whole path on the bench, with test version numbers:

```
tools/ota_publish.sh t-a7670g-bench 0.3.20       # a report every 3 minutes
tools/ota_publish.sh ota-rollback-test 0.3.21    # never confirms itself: three attempts, then back
```

The box is then left with the bench build. Flash the real firmware again over USB, and number your next versions above
the ones of these tests.

## Over the home Wi-Fi

With `WIFI_ENABLED` at 1 and the box on your network, the manifest comes from a retained MQTT message (`cmd/e2008/ota`)
and the image from a plain HTTP address of your LAN, `OTA_URL_PREFIX`
([server/nginx/e2008-updates-lan.conf](../server/nginx/e2008-updates-lan.conf)). `tools/ota_publish.sh` then feeds both paths.

The box has no login for the broker. Set it so that nothing but the publisher can write on `cmd/#`. Otherwise any device of that network could
offer an image.
