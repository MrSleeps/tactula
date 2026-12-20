# Tactula wallpaper feeds

## Connect a device

1. For the hosted service, create a feed in the [Firmware Hub dashboard](https://firmware.mrsleeps.uk/dashboard), choose your collections, and use **Copy feed ID**. For a self-hosted feed, use the key you configured on your server.
2. Open your device's **Wallpapers** page. Under **Pictures**, choose **Tactula feed**.
3. Paste the **Feed key**. Keep the default **Feed server base URL** of `https://firmware.mrsleeps.uk/api/v1/feeds`, or enter the HTTPS base URL for your own server. Clearing the field restores the default.
4. Choose the orientations, picture count and download time, then **Save wallpapers**. Use **Download now** to fetch the feed immediately.

**Daily pictures (Windows Spotlight)** and **Both** still offer Microsoft direct or the Tactula Spotlight mirror. Tactula feed uses the existing downloaded-picture gallery. On internal storage a complete set replaces the previous set. On microSD, older downloads can remain in the archive until you delete them or the archive limit removes them.

If a beta used **My curated feed** under the Spotlight selector, it now opens as **Tactula feed** with its saved key. If it previously used **Both** with the curated feed, it opens in feed-only mode. The uploaded pictures remain available under **My pictures**. Backups include the server URL and omit the key. Enter the key after restoring to a new device or changing servers.

## Host a compatible feed

A static HTTPS server can serve a manifest and prepared JPEGs. Use a certificate trusted by the firmware, with a matching hostname and its complete chain. The current firmware trusts ISRG Root X1 (used by Let's Encrypt), DigiCert Global Root G2 and USERTrust ECC. A local server can use a hostname that resolves on your LAN and a certificate chaining to one of these roots.

Choose a private key with 16–64 ASCII letters, digits or hyphens. Treat it like a password. Anyone with the key and the server address can request the files. Serve all routes directly with HTTP 200 and a `Content-Length` header. The ESP32 uses HTTP/1.0 and the endpoints need to return the uncompressed response body. No redirects or additional authentication headers are needed.

For a server base URL of `https://wallpapers.example.org/feeds` and an example key of `example-feed-0123456789`, Tactula requests:

```text
GET /feeds/example-feed-0123456789/manifest.json
```

Return `application/json` with schema version 1:

```json
{
  "schema": 1,
  "l": [
    "https://wallpapers.example.org/feeds/example-feed-0123456789/source-images/101/l.jpg"
  ],
  "p": [
    "https://wallpapers.example.org/feeds/example-feed-0123456789/source-images/101/p.jpg"
  ]
}
```

- `l` holds landscape images and `p` holds portrait images. Use an empty array for an unused orientation. Put the most recent pictures first. The manifest can contain up to 48 URLs per orientation and is limited to 32 KiB.
- Use absolute HTTPS URLs that exactly match the configured base URL and feed key, followed by `/source-images/<numeric-id>/l.jpg` or `/source-images/<numeric-id>/p.jpg`. The numeric ID is 1–20 decimal digits. Assign a new ID when you replace an image so the device downloads it as a new picture.
- Serve baseline JPEGs as `image/jpeg`. Landscape files are 480 × 320 and portrait files are 320 × 480. Each file is limited to 200 KiB.

A static web root for this example would contain:

```text
feeds/
  example-feed-0123456789/
    manifest.json
    source-images/
      101/
        l.jpg
        p.jpg
```

For Firmware Hub deployments, route `/api/v1/feeds/` to Laravel so the application handles the manifest and JPEG URLs.

## Wallpaper author and licence credits

Photographs in a curated feed may be licensed under Creative Commons BY or
BY-SA. Individual creators, original Wikimedia Commons image links, licence
names/links, and centre-crop/resizing/JPEG conversion notes are provided on
that feed's public **Image credits** page in Firmware Hub.

Open your feed in the [Firmware Hub dashboard](https://firmware.mrsleeps.uk/dashboard)
and choose **Image credits**, or visit:

```text
https://firmware.mrsleeps.uk/feeds/<YOUR-FEED-ID>/credits
```

The credit list is feed-specific and persists for licensed wallpapers previously
served, even after the shared source cache rotates them out. Do not remove
authors' copyright and licence details when redistributing image files.
The Creative Commons wallpaper licences do not change the firmware code licence.

## Verify a feed

- Use **Download now** and check the status on **Wallpapers**. Test the orientations you configured.
