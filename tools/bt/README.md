# tools/bt

`hci_gen.py` writes the HCI command table of the Bluetooth controller
(`devices/src/bluetooth/hci_table.inc`; `devices/README.md`, Bluetooth)
from the Android Bluetooth stack's own packet definitions: for each command
its opcode, its reply (Command Status, or Command Complete with the size of
its return parameters), its Supported Commands bit and its name. Ported from
the user's earlier project's `bt_hci_gen.py`.

The input is `system/pdl/hci/hci_packets.pdl` of AOSP's
`platform/packages/modules/Bluetooth` at the guest's version (Apache-2.0).
It is generator input only and is not kept in the repository; the table
holds facts of the HCI interface and names its source and the input's
SHA-256. The table in the repository is from `android17-release` at
`c77db469de80f86660bc053bec4dee0c5d4b947c` (the API 37 stack):

```sh
curl -fsS 'https://android.googlesource.com/platform/packages/modules/Bluetooth/+/c77db469de80f86660bc053bec4dee0c5d4b947c/system/pdl/hci/hci_packets.pdl?format=TEXT' \
    | base64 -d >hci_packets.pdl
python3 -I tools/bt/hci_gen.py \
    --source 'packages/modules/Bluetooth android17-release c77db469de80, system/pdl/hci/hci_packets.pdl' \
    hci_packets.pdl >devices/src/bluetooth/hci_table.inc
```

Left out (named on stderr): the vendor group (OGF 0x3f), which the
controller answers as unknown commands, and opcodes outside the command
groups 0x01..0x08 (the API 37 file's `LE_CS_REMOVE_CONFIG = 0x0291`).

Tests: `tools-bt-hci-gen` (tooling: made-up definitions with every
construct the generator reads, and its failures) and `devices-bt-hci-table`
(tooling, with `VAN_BT_HCI_PDL` naming the input: the generator writes
exactly the table in the repository).
