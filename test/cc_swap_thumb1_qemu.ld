/* Bare-metal linker script for the Thumb-1 cc_swap_start QEMU regression.
 *
 * Flash (vector table + code) at 0x0, RAM (.bss) at 0x20000000.  The two
 * Cortex-M targets used by cc_swap_thumb1_qemu.sh both map RAM there.
 */
ENTRY(reset_handler)
SECTIONS
{
    . = 0x0;
    .text : {
        KEEP(*(.isr_vector))
        *(.text*)
        *(.rodata*)
    }
    . = 0x20000000;
    .bss : { *(.bss*) *(COMMON) }
    . = ALIGN(8);
    __end = .;
    /DISCARD/ : { *(.ARM.exidx*) *(.comment*) *(.ARM.attributes*) }
}