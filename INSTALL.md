# Installing MinedowsOS

## Building the images

Set up the build environment and configure a build as described in [Building](README.md#building). Then build the image you need from the output folder, for example `output-Clang-amd64-debug`:

| Command | Creates | Use it to |
|---|---|---|
| `ninja bootcd` | `bootcd.iso` | Run MinedowsOS from a CD image, or start MinedowsOS Setup from it and install MinedowsOS on a disk. |

Each target builds everything it needs first, and the files are written to the output folder.

## Installing from the setup CD

Boot `bootcd.iso` in a virtual machine or on a PC, and follow the instructions of MinedowsOS Setup. Setup lists the drives the way Windows Setup does, and can create, delete, format, shrink and extend partitions. It installs MinedowsOS on NTFS and creates the EFI system partition it needs.

## Help

If something goes wrong, report it in [Issues](https://github.com/KRR1751/MinedowsOS/issues) with the architecture, the build type, the commit you built and the steps that lead to the problem. Guides and notes are in the [Wiki](https://github.com/KRR1751/MinedowsOS/wiki), and you can ask the team on [Discord](https://discord.gg/sYxDHqsyqg).
