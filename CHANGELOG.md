# Changelog

## 1.0.0

First release. Based on ESP-Miner 2.16.0-rc0.

**Tuning**
- Auto tuner: finds the highest clock at the lowest stable voltage within your limits for power, heat and errors
- Tests above your error limit are not kept. The limit goes from 0.02% to 5%, and starts at 0.1%
- Results survive restarts and updates, and can be downloaded as CSV
- The VR frequency follows the clock. Three modes, and a comparison between them

**Your own node**
- Solo mining directly on Bitcoin Core, without a pool
- Uses your backup pool while the node is away
- Keeps a found block until the node has it

**Interface**
- New web interface with nine pages, built into the firmware
- Results per core, hash sections, repeated and invalid results
- Pings to the router, the pool server and Stratum

**Connection**
- Faster return after a Wi-Fi drop, and mining goes on meanwhile
- Shares found during a drop are sent afterwards, if the pool resumes the session
- Repeated results are filtered out before they reach the pool
- Keep alive can be turned on and off

**Updates**
- Signed updates from GitHub
- Goes back to the previous version if a new one keeps crashing
- Goes back to the original firmware with one button
- Keeps only the factory version and the current one

**Security**
- The setup hotspot has a password
- The pool password no longer appears in the log
- Limits on the size and depth of requests, so a broken one cannot crash the miner
