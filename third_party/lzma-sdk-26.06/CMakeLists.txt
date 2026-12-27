# Keep the SDK's headers private. libchdr has a separate, namespaced LZMA decoder.
add_library(aw_seven_zip STATIC
  7zArcIn.c 7zBuf.c 7zCrc.c 7zCrcOpt.c 7zDec.c 7zFile.c 7zStream.c
  Bcj2.c Bra.c Bra86.c BraIA64.c CpuArch.c Delta.c Lzma2Dec.c LzmaDec.c)
set_target_properties(aw_seven_zip PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(aw_seven_zip PRIVATE Z7_EXTRACT_ONLY)
target_include_directories(aw_seven_zip SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
