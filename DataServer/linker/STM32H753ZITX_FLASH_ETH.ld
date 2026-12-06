/*
******************************************************************************
**
**  File        : LinkerScript.ld
**
**  Author      : STM32CubeIDE
**
**  Abstract    : Linker script for STM32H7 series
**
**  Project change (room-occupancy gateway):
**    Adds two NOLOAD sections at the start of D2 SRAM (0x30000000) for the
**    Ethernet DMA. main.c configures the MPU so that:
**      0x30000000 .. +1KB   (.eth_desc)    -> Device memory  (DMA descriptors)
**      0x30000000 .. +32KB  (.eth_buffers) -> Normal, NON-cacheable (RX/TX buffers)
**    The Cortex-M7 D-cache therefore never holds stale copies of DMA data.
**    The ETH DMA (D2 domain) cannot reach DTCM, and AXI SRAM is cached, so
**    D2 SRAM is the right home for these buffers.
**                2048Kbytes FLASH and 1056Kbytes RAM
**
**                Set heap size, stack size and stack location according
**                to application requirements.
**
**                Set memory bank area and size if external memory is used.
**
**  Target      : STMicroelectronics STM32
**
**  Distribution: The file is distributed as is, without any warranty
**                of any kind.
**
*****************************************************************************
** @attention
**
** <h2><center>&copy; Copyright (c) 2021 STMicroelectronics.
** All rights reserved.</center></h2>
**
** This software component is licensed by ST under BSD 3-Clause license,
** the "License"; You may not use this file except in compliance with the
** License. You may obtain a copy of the License at:
**                        opensource.org/licenses/BSD-3-Clause
**
****************************************************************************
*/

/* Entry Point */
ENTRY(Reset_Handler)

/* Highest address of the user mode stack */
_estack = ORIGIN(RAM_D1) + LENGTH(RAM_D1);    /* end of RAM */
/* Generate a link error if heap and stack don't fit into RAM */
_Min_Heap_Size = 0x200 ;      /* required amount of heap  */
_Min_Stack_Size = 0x2000 ; /* stack reserve checked at link time (8 KB) */

/* Specify the memory areas */
MEMORY
{
  /* Last 512 KB of bank 2 (sectors 4-7, 0x08180000-0x081FFFFF) are reserved
     for persisted floors / maps / layout (src/persist.c): keep the firmware
     out of them. */
  FLASH (rx)     : ORIGIN = 0x08000000, LENGTH = 1536K
  DTCMRAM (xrw)  : ORIGIN = 0x20000000, LENGTH = 128K
  RAM_D1 (xrw)   : ORIGIN = 0x24000000, LENGTH = 512K
  RAM_D2 (xrw)   : ORIGIN = 0x30000000, LENGTH = 288K
  RAM_D3 (xrw)   : ORIGIN = 0x38000000, LENGTH = 64K
  ITCMRAM (xrw)  : ORIGIN = 0x00000000, LENGTH = 64K
}

/* Define output sections */
SECTIONS
{
  /* The startup code goes first into FLASH */
  .isr_vector :
  {
    . = ALIGN(4);
    KEEP(*(.isr_vector)) /* Startup code */
    . = ALIGN(4);
  } >FLASH

  /* The program code and other data goes into FLASH */
  .text :
  {
    . = ALIGN(4);
    *(.text)           /* .text sections (code) */
    *(.text*)          /* .text* sections (code) */
    *(.glue_7)         /* glue arm to thumb code */
    *(.glue_7t)        /* glue thumb to arm code */
    *(.eh_frame)

    KEEP (*(.init))
    KEEP (*(.fini))

    . = ALIGN(4);
    _etext = .;        /* define a global symbols at end of code */
  } >FLASH

  /* Constant data goes into FLASH */
  .rodata :
  {
    . = ALIGN(4);
    *(.rodata)         /* .rodata sections (constants, strings, etc.) */
    *(.rodata*)        /* .rodata* sections (constants, strings, etc.) */
    . = ALIGN(4);
  } >FLASH

  .ARM.extab   : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
  .ARM : {
    __exidx_start = .;
    *(.ARM.exidx*)
    __exidx_end = .;
  } >FLASH

  .preinit_array     :
  {
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array*))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  } >FLASH

  .init_array :
  {
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array*))
    PROVIDE_HIDDEN (__init_array_end = .);
  } >FLASH

  .fini_array :
  {
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array*))
    PROVIDE_HIDDEN (__fini_array_end = .);
  } >FLASH

  /* used by the startup to initialize data */
  _sidata = LOADADDR(.data);

  /* Initialized data sections goes into RAM, load LMA copy after code */
  .data :
  {
    . = ALIGN(4);
    _sdata = .;        /* create a global symbol at data start */
    *(.data)           /* .data sections */
    *(.data*)          /* .data* sections */
    *(.RamFunc)        /* .RamFunc sections */
    *(.RamFunc*)       /* .RamFunc* sections */

    . = ALIGN(4);
    _edata = .;        /* define a global symbol at data end */
  } >RAM_D1 AT> FLASH

  /* Uninitialized data section */
  . = ALIGN(4);
  .bss :
  {
    /* This is used by the startup in order to initialize the .bss secion */
    _sbss = .;         /* define a global symbol at bss start */
    __bss_start__ = _sbss;
    *(.bss)
    *(.bss*)
    *(COMMON)

    . = ALIGN(4);
    _ebss = .;         /* define a global symbol at bss end */
    __bss_end__ = _ebss;
  } >RAM_D1

  /* ---- Ethernet DMA memory (D2 SRAM, non-cacheable via MPU) ---------- */
  .eth_desc (NOLOAD) :
  {
    . = ALIGN(32);
    __eth_desc_start = .;
    *(.RxDescripSection)
    *(.TxDescripSection)
    . = ALIGN(32);
    __eth_desc_end = .;
  } >RAM_D2

  .eth_buffers ORIGIN(RAM_D2) + 0x400 (NOLOAD) :
  {
    . = ALIGN(32);
    __eth_buf_start = .;
    *(.eth_buffers)
    *(.eth_buffers*)
    . = ALIGN(32);
    __eth_buf_end = .;
  } >RAM_D2

  ASSERT(__eth_desc_start == 0x30000000, "ETH descriptors must start at 0x30000000 (MPU region)")
  ASSERT(__eth_desc_end <= 0x30000400, "ETH descriptors exceed the 1KB Device MPU region")
  ASSERT(__eth_buf_end <= 0x30008000, "ETH buffers exceed the 32KB non-cacheable MPU region")

  /* ---- CPU-only buffers outside AXI SRAM (zeroed in main(), NOLOAD) --- */
  /* D2 SRAM above the 32 KB non-cacheable ETH window: normal cacheable
   * memory (default memory map). Floor-plan SVG pool + room table.
   * Never give these to a DMA. */
  .d2_bss ORIGIN(RAM_D2) + 0x8000 (NOLOAD) :
  {
    . = ALIGN(32);
    __d2_bss_start = .;
    *(.d2_bss)
    *(.d2_bss*)
    . = ALIGN(32);
    __d2_bss_end = .;
  } >RAM_D2

  /* DTCM: fastest RAM for the CPU, not reachable by any DMA. LwIP heap +
   * pools (the ETH driver copies TX data into .eth_buffers and receives
   * into its own pool there), debug log ring, HTTP response scratch. */
  .dtcm_bss (NOLOAD) :
  {
    . = ALIGN(32);
    __dtcm_bss_start = .;
    *(.dtcm_bss)
    *(.dtcm_bss*)
    . = ALIGN(32);
    __dtcm_bss_end = .;
  } >DTCMRAM

  /* User_heap_stack section, used to check that there is enough RAM left */
  ._user_heap_stack :
  {
    . = ALIGN(8);
    PROVIDE ( end = . );
    PROVIDE ( _end = . );
    . = . + _Min_Heap_Size;
    . = . + _Min_Stack_Size;
    . = ALIGN(8);
  } >RAM_D1

  /* Remove information from the standard libraries */
  /DISCARD/ :
  {
    libc.a ( * )
    libm.a ( * )
    libgcc.a ( * )
  }

  .ARM.attributes 0 : { *(.ARM.attributes) }
}


