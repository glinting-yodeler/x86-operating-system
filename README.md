# 32-bit x86 Operating System Kernel

A four-stage CS370 Operating Systems project implemented in C and x86 assembly. Each directory is a separate assignment submission snapshot, rather than a merged or independently verified release. The snapshots show how the kernel evolved through interrupts and device I/O, memory management, processes, and persistent storage.

## Milestones

| Directory | Focus |
| --- | --- |
| `01-interrupts-io/` | Interrupt and system-call interfaces, keyboard and VGA drivers, terminal and shell. |
| `02-memory/` | Physical frame allocation, virtual-memory paging and a kernel heap. |
| `03-processes/` | Timer-driven scheduling, process management, ELF loading and user programs. |
| `04-filesystem/` | Block-device access, VFS, FAT12 support and a hierarchical file system. |

The assignment submissions are incremental and not self-contained: later ZIP archives omit source files from earlier milestones. They are preserved as separate snapshots here so no untested combination is presented as a working final kernel.

## Development and testing

The submissions include Makefiles and kernel test harnesses using QEMU and Pytest. The source archives have not been rebuilt or retested in this published arrangement. Generated object files, disk images and local caches are intentionally excluded.

## Scope

This is educational kernel code written for CS370. The implementation and tests are supplied for inspection; it is not a general-purpose operating system distribution.
