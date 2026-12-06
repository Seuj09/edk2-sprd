_Head:
	/* Set _Entry address */
	adr		x1, _Payload

	/* Jump to the real code */
	b		_Start

	/* Standard ARM64 Linux kernel Image header (64 bytes) */
	.quad	0x00080000				/* text_offset = 512 KiB */
	.quad	UEFI_SIZE				/* image_size */
	.quad	0x000000000000000A		/* flags: LE, 4K pages, place anywhere */
	.quad	0						/* res2 */
	.quad	0						/* res3 */
	.quad	0						/* res4 */
	.ascii	"ARM\x64"				/* magic */
	.long	0						/* res5 */

_Start:
	mov		x4, x1
	ldr		x5, _UefiBase
	cmp		x4, x5
	beq		_Entry
	ldr		x6, _UefiSize

_CopyLoop:
	ldp		x2, x3, [x4], #16
	stp		x2, x3, [x5], #16
	subs	x6, x6, #16
	b.ne	_CopyLoop

	dsb		sy
	ic		iallu
	dsb		sy
	isb
	ldr		x5, _UefiBase

_Entry:
	br		x5

_Dead:
	/* We should never get here */
	b		_Dead

	.align	3
_UefiBase:
	.quad	UEFI_BASE
_UefiSize:
	.quad	UEFI_SIZE

.text
.align 4

_Payload:
	/* Your code will get ran right after this binary */
