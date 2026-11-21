/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The freestanding kernel's image format (kernel/README.md, "The
 * freestanding image") for the stand-in image of runtime-kernel-host: a PIE
 * at 0, one read-only executable segment from the ELF headers to a 16 KiB
 * boundary, one writable segment after it with the dynamic relocations.
 */
ENTRY(van_kernel_entry)

PHDRS
{
  text PT_LOAD FILEHDR PHDRS FLAGS(5);
  data PT_LOAD FLAGS(6);
  dynamic PT_DYNAMIC FLAGS(6);
  note PT_NOTE FLAGS(4);
}

SECTIONS
{
  . = SIZEOF_HEADERS;
  .note.van : { KEEP(*(.note.VirtualAndroidNext)) } :text :note
  .text : { *(.text .text.*) } :text
  .rodata : { *(.rodata .rodata.*) } :text
  . = ALIGN(0x4000);
  .rela.dyn : { *(.rela.*) } :data
  .dynamic : { *(.dynamic) } :data :dynamic
  .dynsym : { *(.dynsym) } :data
  .dynstr : { *(.dynstr) } :data
  .hash : { *(.hash) } :data
  .gnu.hash : { *(.gnu.hash) } :data
  .got : { *(.got) *(.got.plt) } :data
  .data : { *(.data .data.* .data.rel.ro*) } :data
  .bss : { *(.bss .bss.* COMMON) } :data
  /DISCARD/ : { *(.interp) *(.eh_frame*) *(.note.GNU-stack) *(.note.gnu.property) }
}
