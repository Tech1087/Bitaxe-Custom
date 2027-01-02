# Bitaxe-Custom

Custom firmware for the **Bitaxe Gamma 602 and 601**, based on **[ESP-Miner](https://github.com/bitaxeorg/ESP-Miner) 2.16.0-rc0**.

It adds an auto tuner, solo mining on your own Bitcoin node, a new web interface, more data from the chip, and a Wi-Fi and pool connection that recovers faster. This is an independent fork. It is not made or supported by the Bitaxe or ESP-Miner teams.

![Dashboard](doc/images/dashboard.png)

*All pictures use example names and addresses. The tuner results are from a real Gamma 602.*

- [Is it for my miner?](#is-it-for-my-miner)
- [What is different](#what-is-different)
- [Install](#install)
- [How to use it](#how-to-use-it)
- [Update, or go back to the original](#update-or-go-back-to-the-original)
- [Build it yourself](#build-it-yourself)
- [If something goes wrong](#if-something-goes-wrong)
- [Support](#support)
- [Credits and licence](#credits-and-licence)

## Is it for my miner?

| Board | Status |
| --- | --- |
| Bitaxe Gamma 602 | Tested |
| Bitaxe Gamma 601 | Should work: ESP-Miner drives it with the same chip, regulator and fan controller as the 602. Nobody has confirmed it yet, so please [report](../../issues) how it goes |
| Every other Bitaxe | **Not tested. Please do not install it there.** |

> [!WARNING]
> Higher clocks and voltages make more heat and draw more power. They can damage the miner or its power supply. You use this firmware at your own risk. Keep the power limit at or below 24 W with the stock 5 V, 6 A supply.

## What is different

| | ESP-Miner 2.16.0-rc0 | Bitaxe-Custom 1.0.0 |
| --- | --- | --- |
| **Tuning** | Clock and voltage by hand | Also an auto tuner that searches within your limits and keeps the result |
| **Your own node** | Needs a pool | Can also mine directly on your Bitcoin Core node, without a pool |
| **Web interface** | AxeOS | New interface with nine pages, built into the firmware file |
| **Chip data** | Hashrate, error rate, hash sections | Also results per core, repeated and invalid results, and expected against real shares |
| **Version rolling (VR) frequency** | Fixed value | Follows the clock, so no work is done twice. Three modes that you can compare |
| **Latency** | Pool response time | Separate pings to the router, the pool server and Stratum |
| **Wi-Fi drop** | Reconnects after a wait | Tries again at once on the last channel, and keeps mining |
| **Shares found during a drop** | Lost | Sent afterwards, if the pool resumes the session |
| **Repeated results** | Sent, then rejected by the pool | Filtered out. Possible blocks are always sent |
| **Keep alive** | Always on, notices a dead connection after about 90 seconds | About 35 seconds, and you can turn it off |
| **Setup hotspot** | Open | Has a password, which the miner's screen shows |
| **Updates** | File upload | Also signed updates from GitHub, and a return to the previous version if a new one keeps crashing |
| **Installed versions** | Old versions stay | Factory version plus the current one |

The mining code, chip start-up and hardware protection come from ESP-Miner. The original readme is in [doc/original-readme.md](doc/original-readme.md), and the list of changes per version is in [CHANGELOG.md](CHANGELOG.md).

## Install

Your Wi-Fi, pool and payout address are kept.

### From the original firmware (2.15.0 or newer)

1. Download `esp-miner.bin` from the [latest release](../../releases/latest).
2. Open your miner's web page and go to the update page.
3. If it says that updates are locked, press the **BOOT** button on the miner once.
4. Choose `esp-miner.bin` as the **firmware** file and install it. You do not need `www.bin`.
5. The miner restarts after about a minute. Reload the page.

### With a USB cable

See [Build it yourself](#build-it-yourself).

## How to use it

### Auto tuner

![Auto tuner](doc/images/tuning.png)

The tuner looks for the highest clock your chip can hold, at the lowest voltage that keeps it stable. It is off until you start it.

1. Open **Tuning**.
2. Set your limits:
   - **Most power:** 24 W is right for the stock 5 V, 6 A supply. Go higher only with a stronger one.
   - **Hottest chip** and **Hottest regulator:** 65 °C and 90 °C are good values.
   - **Most hardware errors:** 0.02% to 5%. Tests above your limit are not kept. 0.1% is a good start. A higher limit can reach a faster clock, but every error is lost work.
3. To change the clock and voltage range or the test time, open **Search range and test time**.
   - **Smart search** tests only what it needs. This takes a few hours.
   - **Complete map** finds the best setting first, then also measures the rest of the range. This can take most of a day.
4. Press **Start auto tuner**. You can close the page. The miner keeps mining, but the hashrate moves up and down during the tests.

Afterwards the miner stays at the best setting. That setting first has to pass a longer final test, 30 minutes unless you change it.

Good to know:

- After a restart, power cut or update, the miner starts with its last stable setting. An unfinished search then continues.
- If the miner gets too hot or draws too much power later, it steps down to the next lower stable setting. It goes back up when it is cooler.
- **Use this** in the table picks another saved setting, such as one that uses less energy.
- **Go back to …** restores the clock and voltage from before the first run.
- **Download as CSV** saves the results for a spreadsheet.
- If you change the clock or voltage by hand, the tuner turns off.

*Example from the test miner: 775 MHz at 1,190 mV, 1.58 TH/s, 23.8 W and 0.05% errors. Every chip is different, so yours will end up somewhere else.*

### Dashboard

Hashrate, heat, power, latency, chip, shares and connection on one page. **Hashrate** compares the result with what your clock should give. Close to 100% is good.

### ASIC

![ASIC page](doc/images/asic.png)

- **Hash sections:** the chip has four parts. All four should be close to the line.
- **Core map:** one field for each of the 128 cores. Early on it is patchy, because results arrive by chance. After a few hours, a core that stays dark is not working.
- **Hardware errors:** calculations the chip got wrong. Lower is better.
- **Repeated results:** the same result reported twice. A few are normal.

### VR frequency

The chip tries many block versions. The VR frequency sets how fast it moves to the next one. If it moves too slowly, the chip repeats work. You find the setting on the **Tuning** page.

- **Auto** calculates the right value for every clock. Leave it here unless you want to experiment.
- **Follow the clock** scales your base frequency with the clock.
- **Fixed** always uses your base frequency.

**Compare modes** switches between Auto and Follow the clock every 10 minutes and measures both. Let it run for a day.

### Pools, keep alive and latency

![Pools page](doc/images/pools.png)

- **Main pool** and **Backup pool:** the backup is used when the main pool is down. An empty address removes it.
- **Keep alive:** checks a silent pool connection. When it is on, a dead connection is noticed after about 35 seconds. When it is off, this takes about 3 minutes. Leave it on unless your pool or router has trouble with it. A change applies at once, and the miner reconnects.
- **Ping to pool server** is the network delay. **Ping to Stratum** is the time from sending a share to the pool's answer. **Ping to router** shows how good your Wi-Fi is.

A few stale shares are normal. They happen when a new block arrives while your share is on its way.

### Solo mining on your own node

![Your own node](doc/images/node.png)

The miner can work straight from your Bitcoin Core node. There is no pool, no fee and no account: the node says what belongs in the next block, the miner builds it, and a block that it finds goes back to your node. The whole reward goes to your address.

**The chance to find a block is the same as at a solo pool.** With one Bitaxe it is very small. You gain independence, not income.

**1. Prepare the node**

You need Bitcoin Core 29 or newer, fully synced. It can be pruned, and it needs no wallet.

Make a login for the miner with the script that comes with Bitcoin Core:

```bash
python3 share/rpcauth/rpcauth.py bitaxe
```

It prints an `rpcauth=…` line and a password. Add this to `bitcoin.conf`, with your own `rpcauth` line and the address of your miner, and restart the node:

```ini
server=1
rpcbind=0.0.0.0
rpcallowip=127.0.0.1
rpcallowip=192.0.2.10
rpcauth=bitaxe:...
rpcwhitelist=bitaxe:getblocktemplate,submitblock,waitfornewblock,getbestblockhash,getmininginfo
rpcwhitelistdefault=0
```

- `rpcallowip` lets in only this computer and the miner. Give the miner a fixed address in your router.
- `rpcwhitelist` makes sure that this login can only mine. `rpcwhitelistdefault=0` leaves your other logins as they are.
- If a firewall runs on the node, open port 8332 for the miner only.

> [!WARNING]
> The login travels without encryption. Use it only in your own network, and never open port 8332 to the internet.

**2. Set up the miner**

On the **Pools** page, choose **My own Bitcoin node, without a pool** as the type of the main pool:

| Field | Value |
| --- | --- |
| Node address | Address of the node in your network |
| RPC port | 8332 |
| Payout address | Your Bitcoin address. Check it carefully |
| Node login | `bitaxe:` and the password from the script |

Set a normal solo pool as the **Backup pool**. The miner switches to it when the node does not answer, and goes back when it does.

Good to know:

- There are no shares. Only a full block is sent, so **Ping to Stratum** is not shown. **Best share** still shows how close you came.
- When a new block arrives, the miner starts at once on an empty block and adds the transactions a few seconds later.
- Transactions are read once per block. Later ones go into the next block.
- If you find a block while the node is away, the miner keeps it and tries again for up to an hour.

This was tested with Bitcoin Core 32.2 on a test network, where the node accepted the blocks. A real block has not been found with it yet.

### Other pages

- **Network:** Wi-Fi, name of the miner and hotspot password.
- **Best shares:** your highest shares.
- **Log:** live log with a filter and a download.
- **Other miners:** other miners on your network that run ESP-Miner.
- **System:** updates, screen, password and restart.

Set a password under **System → Access** if other people use your network. Anyone who can change settings can also change the payout address.

## Update, or go back to the original

![System page](doc/images/system.png)

Everything is on the **System** page. If updates are locked, press the **BOOT** button on the miner once. That unlocks them for 2 minutes.

**Update this firmware:** press **Check for updates**, then **Install**. The miner looks for updates only when you press the button.

- Every release is signed. The miner refuses a file that was changed or that is not signed with the right key.
- Mining goes on during the download. Only the restart interrupts it.
- A new version is on trial for its first 10 minutes of good mining. If it crashes three times in that time, the previous version starts again.
- After that, older versions are removed. The factory version and the current one stay.

**Go back to the original:** press **Go back to the original firmware**. The miner downloads the newest stable ESP-Miner from [its makers](https://github.com/bitaxeorg/ESP-Miner/releases). Wi-Fi and pool settings stay. Clock and voltage go back to 525 MHz and 1,150 mV.

## Build it yourself

You need [ESP-IDF 6.1](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/get-started/index.html). You do not need Node.js, because the web interface is part of the source.

```bash
git clone --recursive https://github.com/Tech1087/Bitaxe-Custom.git
cd Bitaxe-Custom
. ~/esp/esp-idf-v6.1/export.sh     # where you installed ESP-IDF
idf.py build
```

Install over Wi-Fi with `build/esp-miner.bin`, or with a USB cable:

```bash
idf.py -p /dev/ttyACM0 flash monitor
```

This keeps your settings. Do not use `erase-flash`: it deletes them, together with the board's factory data.

The API is described in [main/http_server/openapi.yaml](main/http_server/openapi.yaml).

If you publish your own version, change `FIRMWARE_REPO` in `main/firmware_info.h` and the key in `main/update_key.h`.

## If something goes wrong

| What you see | What to do |
| --- | --- |
| The page looks old or broken after an update | Reload it with Ctrl + F5 |
| "Press the BOOT button" | Press **BOOT** on the miner once, then try again within 2 minutes |
| The tuner finds no stable setting | Lower **Clock from**, or raise the highest voltage, the power limit or the error limit |
| "The node refuses the login" | The user or password is wrong, or the node was not restarted |
| "The node refuses this miner" | Check the miner's address in `rpcallowip` and the calls in `rpcwhitelist` |
| "No answer from the node" | Check the address, `rpcbind` and the firewall of the node |
| The tuner stops after several restarts | The power supply is probably too weak. Lower the power limit |
| The miner does not join your Wi-Fi | Wait for the hotspot. The miner's screen shows its name and password |
| Anything else | Open an [issue](../../issues). Add the log from the **Log** page, but remove your payout address, Wi-Fi name and IP addresses first |

Please do not report problems with this fork to the ESP-Miner project.

## Support

If this firmware is useful to you, you can support it with a Bitcoin donation:

```
bc1q8t24zyc6rxspszjxnkkez80r5w4mztxhx49m9tvdglzfhejg69rsn4c4qe
```

The firmware has no developer fee, and it never mines to this address.

Most of the work in here comes from the ESP-Miner and Bitaxe projects, so please consider [supporting them](https://github.com/bitaxeorg) too.

## Credits and licence

- **[ESP-Miner](https://github.com/bitaxeorg/ESP-Miner)** by the Open Source Miners United community and [all its contributors](https://github.com/bitaxeorg/ESP-Miner/graphs/contributors). This firmware is a fork of it and would not exist without it.
- **[Bitaxe](https://github.com/bitaxeorg)**, the open source miner hardware.
- **[ESP-Miner-NerdQAxePlus](https://github.com/shufps/ESP-Miner-NerdQAxePlus)** and nerd-os-rs by shufps. The code that builds blocks for your own node comes from there.
- The interface uses the [Saira](https://github.com/Omnibus-Type/Saira) font by Omnibus-Type, under the [SIL Open Font License](main/http_server/www/saira-LICENSE.txt).

Licensed under the [GNU General Public License v3.0](LICENSE), like ESP-Miner. The source of every release is in this repository. There is no warranty.
