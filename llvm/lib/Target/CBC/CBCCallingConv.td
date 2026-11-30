// Argument and result locations of CBC (ClangCBC, MethodAbiKind::C) functions.
// The engine places arguments by signature order (cbc-engine PlatformTraits), so
// these tables mirror IR_HEAD_AREA / FR_HEAD_AREA of the host flavour. The `sret`
// pointer is a plain first integer argument in both flavours (the engine does not
// set the SRET flag for C methods, agents/01 section 3).

// ClangCBC places every argument itself: the engine only passes registers and stack words through, so these
// tables are the whole ABI (agents/c2_calls.md section 3). Stack arguments are untyped slots 0..K-1 of the caller
// (8 bytes each; 16-byte aligned values start at an even slot) that the callee reads through the tail register.

// x86-64 flavour (System V): IR1..IR6, FR0..FR7, stack arguments through the tail register IR7.
def CC_CBC_X64 : CallingConv<[
  CCIfByVal<CCPassByVal<8, 8>>,
  // __int128 (two i64 parts): both in consecutive registers, or both on the stack at 16-byte alignment.
  CCIfType<[i64], CCCustom<"CC_CBC_Int128_X64">>,
  CCIfType<[i32, i64], CCAssignToReg<[IR1, IR2, IR3, IR4, IR5, IR6]>>,
  CCIfType<[i32, i64], CCAssignToStack<8, 8>>,
  CCIfType<[f32, f64], CCAssignToReg<[FR0, FR1, FR2, FR3, FR4, FR5, FR6, FR7]>>,
  CCIfType<[f32, f64], CCAssignToStack<8, 8>>
]>;

// AArch64 flavour (AAPCS64): IR1..IR8 (x0-x7), IR9 (x8) carries the indirect-result pointer, FR0..FR7,
// stack arguments through the tail register IR10.
def CC_CBC_A64 : CallingConv<[
  CCIfByVal<CCPassByVal<8, 8>>,
  CCIfSRet<CCIfType<[i64], CCAssignToReg<[IR9]>>>,
  // __int128: an even/odd register pair, or the stack at 16-byte alignment (and no more registers).
  CCIfType<[i64], CCCustom<"CC_CBC_Int128_A64">>,
  // Homogeneous aggregates and small composites arrive as arrays of scalars: all members in consecutive
  // registers, or all of them on the stack.
  CCIfConsecutiveRegs<CCCustom<"CC_CBC_Block_A64">>,
  CCIfType<[i32, i64], CCAssignToReg<[IR1, IR2, IR3, IR4, IR5, IR6, IR7, IR8]>>,
  CCIfType<[i32, i64], CCAssignToStack<8, 8>>,
  CCIfType<[f32, f64], CCAssignToReg<[FR0, FR1, FR2, FR3, FR4, FR5, FR6, FR7]>>,
  CCIfType<[f32, f64], CCAssignToStack<8, 8>>
]>;

// Results: IR1, IR2 and FR0, FR1 on x86-64 (rax:rdx, xmm0:xmm1), plus FR2, FR3 on AArch64 (d0..d3: HFAs of up to
// four members). Aggregates that do not fit are demoted to a hidden sret pointer by CanLowerReturn.
def RetCC_CBC_X64 : CallingConv<[
  CCIfType<[i32, i64], CCAssignToReg<[IR1, IR2]>>,
  CCIfType<[f32, f64], CCAssignToReg<[FR0, FR1]>>
]>;
def RetCC_CBC_A64 : CallingConv<[
  CCIfType<[i32, i64], CCAssignToReg<[IR1, IR2]>>,
  CCIfType<[f32, f64], CCAssignToReg<[FR0, FR1, FR2, FR3]>>
]>;
