/* CH32V307VCT6. 128K / 32K is inside every flash/RAM split the option bytes allow, so the split does not matter. */
ENTRY(_start)
__stack_size = 4096;

MEMORY
{
	FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 128K
	RAM  (xrw) : ORIGIN = 0x20000000, LENGTH = 32K
}

SECTIONS
{
	.init : {
		KEEP(*(.init))
		. = ALIGN(64);
		KEEP(*(.vector))
	} > FLASH

	.text : {
		*(.text .text.*)
		*(.rodata .rodata.* .srodata .srodata.*)
		. = ALIGN(4);
	} > FLASH

	.data : {
		_sdata = .;
		PROVIDE(__global_pointer$ = . + 0x800);
		*(.sdata .sdata.*)
		*(.data .data.*)
		. = ALIGN(4);
		*(.hot .hot.*)
		. = ALIGN(4);
		_edata = .;
	} > RAM AT > FLASH
	_sidata = LOADADDR(.data);

	.bss : {
		_sbss = .;
		*(.sbss .sbss.*)		/* first: within reach of gp */
		*(.bss .bss.* COMMON)
		. = ALIGN(4);
		_ebss = .;
	} > RAM

	.noinit (NOLOAD) : {
		*(.noinit .noinit.*)
		. = ALIGN(4);
		_enoinit = .;
	} > RAM

	_estack = ORIGIN(RAM) + LENGTH(RAM);

	/DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) *(.note*) }
}

ASSERT(_enoinit + __stack_size <= _estack, "RAM overflows into the 4 KiB stack")
