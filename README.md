# SNSX

`SNSX` now has two bootable editions:

1. `SNSX.iso`
   The original `x86` GRUB build for Intel/AMD virtual machines.
2. `SNSX-VBox-ARM64.iso`
   The new `ARM64 UEFI` build made specifically for Oracle VirtualBox on Apple Silicon Macs.

If you are on an Apple Silicon Mac and want to use VirtualBox, the file you should attach is:

```text
SNSX-VBox-ARM64.iso
```

That is the important fix for your `VBOX_E_PLATFORM_ARCH_NOT_SUPPORTED` problem. VirtualBox on Apple Silicon boots `Arm64` guests, so I added a separate `Arm64` SNSX build for that platform.

## What Exists Now

### Apple Silicon VirtualBox Edition

The ARM64 VirtualBox build includes:

- UEFI AArch64 boot
- Startup launcher UI
- Standalone SNSX shell
- Writable RAM filesystem
- File commands: `ls`, `tree`, `cd`, `open`, `find`, `cat`, `stat`, `touch`, `new`, `write`, `append`, `mkdir`, `rm`, `cp`, `mv`
- File manager app: `files`
- Calculator app: `calc`
- Text editor app: `edit FILE`
- Built-in install docs: `guide`, `/docs/INSTALL.TXT`, `/docs/QUICKSTART.TXT`

### Original x86 Edition

The older x86 build is still present and still works on x86 virtual machines. It includes:

- GRUB ISO boot
- Custom BIOS boot image
- C + NASM monolithic kernel
- GDT, IDT, paging, PIT, keyboard IRQ, ATA probe
- Writable RAM VFS
- Shell apps and text-mode UI

## Build Requirements

On your Apple Silicon Mac, install:

```bash
brew install i686-elf-binutils i686-elf-gcc i686-elf-grub xorriso nasm qemu llvm lld mtools
```

## Build Commands

### Build the Apple Silicon VirtualBox ISO

```bash
make vbox-arm64
```

This creates:

```text
SNSX-VBox-ARM64.iso
```

### Run the ARM64 build locally in QEMU

```bash
make run-arm64
```

### Build the ISO and auto-create the correct ARM64 VirtualBox VM

```bash
make virtualbox-vm VM_NAME=SNSX
```

This builds `SNSX-VBox-ARM64.iso`, creates an `Arm64` EFI VM, and attaches the ISO.

### Build the original x86 ISO

```bash
make
```

This creates:

```text
SNSX.iso
```

### Build the original custom x86 boot image

```bash
make custom-image
```

This creates:

```text
SNSX.img
```

## Exact VirtualBox Procedure For Your Apple Silicon Mac

These are the steps you should follow now.

### 1. Build the correct ISO

From the SNSX project directory:

```bash
make vbox-arm64
```

Make sure this file exists:

```text
SNSX-VBox-ARM64.iso
```

Or let SNSX create the VM for you:

```bash
make virtualbox-vm VM_NAME=SNSX
```

### 2. Open Oracle VirtualBox

Launch VirtualBox.

### 3. Create a new virtual machine

1. Click `New`
2. Set the VM name to:

```text
SNS
```

or:

```text
SNSX
```

3. Make sure the machine is an `Arm64` guest
4. Leave EFI/UEFI boot enabled
5. Give it at least `512 MB` RAM

If VirtualBox offers an unattended install option, turn it off. SNSX is not a Linux installer ISO.

Important:

- Do not reuse your old `SN` or `SNS` x86 VMs on Apple Silicon.
- That exact x86-vs-ARM mismatch is what caused `VBOX_E_PLATFORM_ARCH_NOT_SUPPORTED`.
- Create a new ARM64 VM instead, or recreate an old one with the helper script.

### 4. Attach the ISO

Open:

```text
Settings -> Storage
```

Attach this file to the virtual optical drive:

```text
SNSX-VBox-ARM64.iso
```

### 5. Start the VM

Start the machine.

If the firmware opens a boot manager instead of directly starting SNSX:

1. Choose the optical drive entry
2. Or choose the UEFI CD/DVD boot option
3. Then continue booting

### 5A. One-command VM creation with VBoxManage

You can skip the manual VM creation and let SNSX configure it:

```bash
make virtualbox-vm VM_NAME=SNSX
```

Or run the helper directly:

```bash
./tools/create_virtualbox_arm64_vm.sh SNSX
```

If you already have an old x86 VM with that same name and want to replace it:

```bash
REPLACE=1 ./tools/create_virtualbox_arm64_vm.sh SNSX
```

### 6. First commands to try inside SNSX

Once SNSX starts, try:

```text
launcher
help
apps
ls /home
cat /home/WELCOME.TXT
open /docs/QUICKSTART.TXT
append /home/JOURNAL.TXT first boot on VirtualBox
calc 7*(8+1)
files
edit /home/NOTES.TXT
```

## Apple Silicon VirtualBox File Summary

For your Mac:

```text
Use SNSX-VBox-ARM64.iso in VirtualBox
```

Do not use this file on Apple Silicon VirtualBox:

```text
SNSX.iso
```

That file is the older x86 build and is only for x86 virtual machines.

## ARM64 SNSX Commands

The Apple Silicon VirtualBox edition supports:

- `help`
- `apps`
- `clear`
- `pwd`
- `ls [PATH]`
- `tree [PATH]`
- `cd DIR`
- `open PATH`
- `find NAME`
- `cat FILE`
- `stat PATH`
- `touch FILE`
- `new FILE`
- `write FILE TEXT`
- `append FILE TEXT`
- `mkdir DIR`
- `rm PATH`
- `cp SRC DST`
- `mv SRC DST`
- `launcher`
- `files`
- `calc [EXPR]`
- `edit FILE`
- `guide`
- `about`
- `reboot`

## File Manager App

Launch:

```text
files
```

Inside the file manager:

- `open N`
- `edit N`
- `cd N`
- `del N`
- `mkdir NAME`
- `new NAME`
- `ren N NAME`
- `copy N NAME`
- `up`
- `quit`

## Text Editor App

Launch:

```text
edit /home/NOTES.TXT
```

Commands inside the editor:

- `.save`
- `.quit`
- `.show`
- `.clear`
- `.help`

## Calculator App

Examples:

```text
calc 12*(7-3)
calc
```

## Project Layout

```text
boot/           x86 boot code
kernel/         x86 kernel
drivers/        x86 low-level drivers
arm64/          Apple Silicon VirtualBox edition source
include/        shared freestanding headers
lib/            string/memory helpers shared by both builds
iso/            x86 GRUB ISO staging
iso-arm64/      ARM64 EFI ISO staging
rootfs/         x86 initrd content
tools/          host-side image tools
```

## Verified Artifacts

The following now build successfully:

- `SNSX.iso`
- `SNSX.img`
- `SNSX-VBox-ARM64.iso`

The ARM64 VirtualBox edition was also boot-tested under AArch64 UEFI in QEMU before being handed off as the VirtualBox target.
