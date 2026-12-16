# BLE protocol v1

| GATT item | UUID | Access |
| --- | --- | --- |
| Service | `7d710000-9332-4aa9-9946-91c0327c0001` | |
| Command characteristic | `7d710001-9332-4aa9-9946-91c0327c0001` | Encrypted write with response |
| Reply characteristic | `7d710002-9332-4aa9-9946-91c0327c0001` | Encrypted read |

The tracker accepts one connection and one outstanding request. Commands are ASCII.
Split writes into fragments up to `MTU-3` bytes and terminate the frame with
`\n`. The frame limit is 511 bytes including the newline. Replies fit 511
bytes. Android requests MTU 517 and supports chunked writes and long
characteristic reads at the default MTU.

```
<request-id> CHALLENGE\n
<request-id> HELLO setup=0 salt=<32hex> nonce=<32hex> auth=key
```

Use the request ID to match the polled reply to its request. When `setup=1`,
the tracker accepts unsigned commands over the encrypted connection.
Commissioning ends when the tracker saves the owner. The salt field remains
for compatibility. Authentication uses the independent BLE key.

The 32-byte BLE key authenticates commands. The nonce expires after 30 minutes
and applies to one connection. Start at sequence 1 and increase the sequence
number with each command. A new `CHALLENGE` resets it. Encode HMAC-SHA256 in
lowercase hex.

```
C\n<nonce>\n<sequence>\n<command>
R\n<nonce>\n<sequence>\n<response-body>
```

The request and response use these formats.

```
<request-id> SEC <sequence> <request-hmac> <command>\n
<request-id> SEC <sequence> <response-hmac> <response-body>
```

After provisioning, the tracker verifies the command MAC before running a
command. The phone verifies the response MAC. Five failed MAC attempts block
BLE authentication for 30 minutes across reconnects. A device reboot clears
the block.

`OWNER SET <phone> PIN <pin> KEY <64hex>` saves ownership and the app key
together. SMS commissioning can omit KEY. The owner can retrieve the
firmware-generated key with `GET BLEKEY`. To rotate the key, use
`SET BLE_KEY <64hex>`. The response uses the old key. Subsequent requests
require the new key. If the response is lost, the owner can recover the key by
SMS.

LE Secure Connections Just Works encrypts the radio channel without
authenticating the peer during initial pairing. Commission in a trusted
physical setting. After setup, all BLE clients share one application key,
independent of the SMS guest PIN. Rotating the key revokes every client using
it. The device stores the key in unencrypted flash.

## Cloud onboarding

`IDENTIFY` returns `OK id=<12hex> cloud=<0|1> auto=<0|1> sim_phone=<number|-> upload=1`.
The ID uses the Wi-Fi station MAC. The SIM number comes from `AT+CNUM` when
available. The app asks the user to confirm or enter it.

`CLAIM <64-lowercase-hex-server-challenge>` returns `OK proof=<64hex>`.
Both commands require the existing signed BLE envelope after local commissioning.
Before commissioning they are allowed over the encrypted setup connection.
The proof is HMAC-SHA256 with factory `cloud/claim_key`, over the ASCII bytes
`spurtrak-claim` + newline + the challenge. The per-device key is SHA256 of the
opaque device token issued by `tracker-admin`. The tracker keeps the token
and claim key private. Keep backend token hashes private too.

The authenticated app obtains a five-minute challenge from the backend, applies
and rereads local settings, then relays the proof to claim the device. Challenges
are bound to account and device. An already claimed device cannot be taken by a
second account. Same-owner retries succeed without modifying existing metadata.
If the setup response is lost, reconnect. The phone saves its generated BLE
key before writing ownership.

## Power and replies

`GET CONFIG` and the backend's `GET SETTINGS` report the current automatic
`record` and `send` intervals separately. They also report `power=auto`, `cycle`,
`battery_mv`, `battery_percent` and `external_power`. A battery estimate of
`-1` means unavailable. `STATUS` includes the power and battery reading.

Deep sleep closes the BLE connection. On reset the tracker opens a two-minute
configuration window if Bluetooth is enabled. See the [power policy](runtime.md#power-and-motion)
and [command reference](commands.md#command-reference).

### Automatic registration (firmware 0.12.0+)

When `IDENTIFY` includes `auto=1`, configure owner and network before requesting
an account challenge. Send `UPLOAD NOW`, then poll authenticated `GET CLOUD`
until `registered=1`. This uses the board's mobile connection, not the phone's
Bluetooth connection, to register its persisted credentials. Android waits up
to five minutes and retains settings/drafts on timeout. A server status of 409
requires resolving an identity conflict; it must not trigger key regeneration.
Then use the existing server challenge and `CLAIM` proof exchange. After the
account link succeeds, request another upload. With `auto=0` or no `auto` field,
keep the legacy preflight and challenge flow.
