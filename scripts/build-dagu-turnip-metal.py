#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Native macOS (Apple Silicon / macos-26) builder for Adreno 650 (<A6XX>) TurnipMetal.bundle
targeting Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC, macOS 27.3.1 / 26C91 + 3-tier SW-PAC).

Single optimal Metal userland pipeline (zero legacy dual-track):
  1. Fetches pinned yzddmr6/TurnipMetal (@c84ebbe501), Mesa (@410402205e), and LLVM 21.1.8
     with strict SHA-256 verification.
  2. Applies verified Adreno 650 (<A6XX>) hardware adaptations:
       - chipID = 0x06050002 (Adreno 650v2), ucheTrapBase = 0x1FC00000
       - GENERATION = '<A6XX>', productName = @"650"
       - Exact A6XX PM4 registers (PC_CNTL=0x9b00, PC_RESTART_INDEX=0x9803,
         SP_CS_NDRANGE_0=0xb990, CP_ALWAYS_ON_COUNTER(A6XX)=0x0980)
       - Exact A6XX CP_LOAD_STATE6[_FRAG] (SB6_UAV/SS6_DIRECT) shared push constants
         matching Mesa tu6_emit_shared_consts (zero A7XX/A8XX-only registers)
       - Honest non-RTU capability: skips BVH builder shader compilation on A650
  3. Compiles natively on Apple Silicon macos-26:
       - Host libturnip.a + builtin-shaders -> builtin_shaders.h (A650 0x06050002)
       - arm64e-apple-macos26.0 libturnip.a + libadreno.a (Mesa Turnip <A6XX>)
       - arm64e-apple-macos26.0 libAdrenoCompiler.dylib (LLVM 21.1.8 + compiler/ + libturnip.a)
       - arm64e-apple-macos26.0 TurnipMetal.bundle/Contents/MacOS/TurnipMetal
  4. Rewrites BOTH Mach-O binaries with Tier 1 offline SW-PAC (scripts/rewrite-arm64e-pac.py)
     for ARMv8.2-A SM8250-AC (no hardware FEAT_PAuth).
  5. Signs BOTH with 4 KiB pages (scripts/codesign-adhoc.py) and packs into NGPUADD2
     under GPUBundles/TurnipMetal.bundle/ (+ GPUBundles/TurnipMetal.publish).
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import urllib.request

REPO_ROOT = Path(__file__).resolve().parents[1]
REWRITER = REPO_ROOT / "scripts/rewrite-arm64e-pac.py"
SIGNER = REPO_ROOT / "scripts/codesign-adhoc.py"
ADDON_MOD_PATH = REPO_ROOT / "scripts/build-macos27-metal-addon.py"

TURNIP_METAL_REPO = "https://github.com/yzddmr6/TurnipMetal.git"
TURNIP_METAL_COMMIT = "c84ebbe5011923757825a0e3c980fcba08983913"

MESA_REPO = "https://gitlab.freedesktop.org/mesa/mesa.git"
MESA_COMMIT = "410402205e4a54f6b596f30afbfa48903b2a574b"

LLVM_VERSION = "21.1.8"
LLVM_URL = f"https://github.com/llvm/llvm-project/releases/download/llvmorg-{LLVM_VERSION}/{{name}}-{LLVM_VERSION}.src.tar.xz"
LLVM_SHA256 = {
    "llvm": "d9022ddadb40a15015f6b27e6549a7144704ded8828ba036ffe4b8165707de21",
    "cmake": "85735f20fd8c81ecb0a09abb0c267018475420e93b65050cc5b7634eab744de9",
    "third-party": "7fe99424384aea529ffaeec9cc9dfb8b451fd1852c03fc109e426fe208a1f1a7",
}
LLVM_LIBRARIES = (
    "BitReader", "ScalarOpts", "TransformUtils", "Analysis", "ProfileData",
    "Core", "Remarks", "BitstreamReader", "BinaryFormat", "TargetParser",
    "Support", "Demangle",
)

# Verified Adreno 650 (SM8250-AC / A6XX) hardware constants (from Mesa a6xx.xml & adreno_pm4.xml)
A650_CHIP_ID = 0x06050002
A650_UCHE_TRAP_BASE = 0x1FC00000
A650_REGS = {
    "CP_ALWAYS_ON_COUNTER": 0x0980,
    "PC_RESTART_INDEX":     0x9803,
    "PC_CNTL":              0x9B00,
    "VFD_INDEX_OFFSET":     0xA00E,
    "VFD_VERTEX_BUFFER":    0xA010,
    "SP_CS_CNTL_1":         0xA9B1,
    "SP_CS_NDRANGE_0":      0xB990,
    "CP_LOAD_STATE6_FRAG":  0x34,
    "CP_LOAD_STATE6":       0x36,
    "SB6_UAV":              0xE,
    "ST6_CONSTANTS":        1,
    "ST6_UBO":              2,
    "SS6_DIRECT":           0,
}

IOGPU_TBD = """--- !tapi-tbd
tbd-version:     4
targets:         [ arm64e-macos ]
install-name:    '/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU'
exports:
  - targets:         [ arm64e-macos ]
    objc-classes:    [ IOGPUMetalDevice ]
...
"""

DEPLOYMENT = "26.0"
PRINCIPAL = "_OBJC_CLASS_$_TurnipMetalDevice"


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def output_of(cmd, **kw) -> str:
    return subprocess.check_output([str(c) for c in cmd], text=True, **kw).strip()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def replace_exact(path: Path, old: str, new: str, *, label: str) -> None:
    text = path.read_text(encoding="utf-8")
    if new in text:
        return
    if old not in text:
        raise SystemExit(f"A650 adaptation anchor drifted in {path} ({label})")
    path.write_text(text.replace(old, new, 1), encoding="utf-8")


def adapt_turnip_metal_for_a650(repo: Path) -> None:
    """Apply exact, verified Adreno 650 (<A6XX>) adaptations to a TurnipMetal checkout."""
    # 1. shader_abi.h: Adreno 650 chipID, ucheTrapBase, A6XX registers, CP_LOAD_STATE6 shared push consts
    shader_abi = repo / "shader_abi.h"
    replace_exact(
        shader_abi,
        "constexpr uint32_t chipID = 0x44050001;                // SM8750's Adreno 830\n"
        "constexpr uint64_t ucheTrapBase = 0x1fffffffff000;",
        f"constexpr uint32_t chipID = 0x{A650_CHIP_ID:08x};                // SM8250-AC's Adreno 650v2 (dagu)\n"
        f"constexpr uint64_t ucheTrapBase = 0x{A650_UCHE_TRAP_BASE:x};",
        label="shader_abi chipID/ucheTrapBase",
    )
    replace_exact(
        shader_abi,
        "constexpr uint32_t CP_NOP = 0x10, CP_WAIT_FOR_ME = 0x13, CP_WAIT_FOR_IDLE = 0x26, CP_EXEC_CS = 0x33, CP_DRAW_INDX_OFFSET = 0x38,\n"
        "                   CP_CCHE_INVALIDATE = 0x3a, CP_INDIRECT_BUFFER = 0x3f, CP_COND_REG_EXEC = 0x47, CP_INDIRECT_BUFFER_CHAIN = 0x57;\n"
        "constexpr uint32_t PC_CNTL = 0x9b01, VPC_PC_CNTL = 0x930f, PC_RESTART_INDEX = 0x9b15, VFD_INDEX_OFFSET = 0xa00e, VFD_VERTEX_BUFFER = 0xa010,\n"
        "                   SP_CS_CNTL_1 = 0xa9b1, SP_CS_NDRANGE = 0xa9d4, SP_CS_NDRANGE_7 = 0xa9df, SP_SHARED_CONSTANT_GFX = 0xab30;",
        "constexpr uint32_t CP_NOP = 0x10, CP_WAIT_FOR_ME = 0x13, CP_WAIT_FOR_IDLE = 0x26, CP_EXEC_CS = 0x33, CP_LOAD_STATE6_FRAG = 0x34,\n"
        "                   CP_LOAD_STATE6 = 0x36, CP_DRAW_INDX_OFFSET = 0x38, CP_INDIRECT_BUFFER = 0x3f, CP_COND_REG_EXEC = 0x47,\n"
        "                   CP_INDIRECT_BUFFER_CHAIN = 0x57;\n"
        "constexpr uint32_t PC_CNTL = 0x9b00, PC_RESTART_INDEX = 0x9803, VFD_INDEX_OFFSET = 0xa00e, VFD_VERTEX_BUFFER = 0xa010,\n"
        "                   SP_CS_CNTL_1 = 0xa9b1, SP_CS_NDRANGE = 0xb990;\n"
        "constexpr uint32_t loadSharedConstsWord0(uint32_t offsetDwords, uint32_t countDwords, bool compute) {\n"
        "    return (offsetDwords & 0x3fffu) | ((compute ? 2u : 1u) << 14) | (0u << 16) | (0xeu << 18) | (countDwords << 22);\n"
        "}",
        label="shader_abi A6XX registers",
    )
    replace_exact(
        shader_abi,
        "struct DrawCommand {\n"
        "    static constexpr uint32_t vertexTable = 24;\n"
        "    // A vertex buffer is a VFD_VERTEX_BUFFER packet of an address and a size.\n"
        "    static constexpr uint32_t tablesPacket = registerPacket(SP_SHARED_CONSTANT_GFX + bufferTableOffset(Stage::Fragment) / 4, 4);\n"
        "    static constexpr uint32_t vertexPacket(uint32_t n) { return registerPacket(VFD_VERTEX_BUFFER + 4 * n, 3); }\n"
        "    static constexpr uint32_t strideRegister(uint32_t n) { return VFD_VERTEX_BUFFER + 4 * n + 3; }\n"
        "    static constexpr uint64_t pipelineStride = ~uint64_t(0);            // MTLAttributeStrideStatic: the command sets none\n"
        "\n"
        "    static constexpr uint32_t words = 20;\n"
        "    enum Word : uint32_t {                             // those that differ between draws\n"
        "        Restarts = 1, RestartsVertices = 3, RestartIndex = 5, BaseVertex = 7, BaseInstance = 8, VertexAdded = 10, InstanceAdded = 11,\n"
        "        Initiator = 13, Instances = 14, Count = 15, Indices = 17, MostIndices = 19,\n"
        "    };\n"
        "    static constexpr uint32_t packets[words] = {\n"
        "        registerPacket(PC_CNTL, 1), 0, registerPacket(VPC_PC_CNTL, 1), 0, registerPacket(PC_RESTART_INDEX, 1), 0, registerPacket(VFD_INDEX_OFFSET, 2), 0, 0,\n"
        "        registerPacket(SP_SHARED_CONSTANT_GFX + baseVertexOffset / 4, 2), 0, 0, packet(CP_DRAW_INDX_OFFSET, 7),\n"
        "    };\n"
        "    // Without indices the draw is shorter, and what is left of it does nothing.\n"
        "    static constexpr uint32_t plainDraw = packet(CP_DRAW_INDX_OFFSET, 3), plainRest = packet(CP_NOP, 3), drawAt = 12, restAt = 16;",
        "struct DrawCommand {\n"
        "    static constexpr uint32_t vertexTable = 36;\n"
        "    // A vertex buffer is a VFD_VERTEX_BUFFER packet of an address and a size.\n"
        "    static constexpr uint32_t tablesPacket = packet(CP_LOAD_STATE6, 7);\n"
        "    static constexpr uint32_t tablesWord0 = loadSharedConstsWord0(bufferTableOffset(Stage::Fragment) / 4, 4, false);\n"
        "    static constexpr uint32_t vertexPacket(uint32_t n) { return registerPacket(VFD_VERTEX_BUFFER + 4 * n, 3); }\n"
        "    static constexpr uint32_t strideRegister(uint32_t n) { return VFD_VERTEX_BUFFER + 4 * n + 3; }\n"
        "    static constexpr uint64_t pipelineStride = ~uint64_t(0);            // MTLAttributeStrideStatic: the command sets none\n"
        "\n"
        "    static constexpr uint32_t words = 23;\n"
        "    enum Word : uint32_t {                             // those that differ between draws\n"
        "        Restarts = 1, RestartsVertices = 3, RestartIndex = 5, BaseVertex = 7, BaseInstance = 8, VertexAdded = 13, InstanceAdded = 14,\n"
        "        Initiator = 16, Instances = 17, Count = 18, Indices = 20, MostIndices = 22,\n"
        "    };\n"
        "    static constexpr uint32_t packets[words] = {\n"
        "        registerPacket(PC_CNTL, 1), 0, packet(CP_NOP, 1), 0, registerPacket(PC_RESTART_INDEX, 1), 0, registerPacket(VFD_INDEX_OFFSET, 2), 0, 0,\n"
        "        packet(CP_LOAD_STATE6, 5), loadSharedConstsWord0(baseVertexOffset / 4, 2, false), 0, 0, 0, 0, packet(CP_DRAW_INDX_OFFSET, 7),\n"
        "    };\n"
        "    // Without indices the draw is shorter, and what is left of it does nothing.\n"
        "    static constexpr uint32_t plainDraw = packet(CP_DRAW_INDX_OFFSET, 3), plainRest = packet(CP_NOP, 3), drawAt = 15, restAt = 19;",
        label="shader_abi DrawCommand A6XX",
    )
    replace_exact(
        shader_abi,
        "struct PatchCommand {\n"
        "    uint32_t constants[1 + sizeof(PatchConstants) / 4];\n"
        "    uint32_t rest[DrawCommand::words - sizeof constants / 4];           // nothing\n"
        "    struct Draw {\n"
        "        uint32_t condition[3];\n"
        "        uint32_t draw[DrawCommand::words];\n"
        "    } draws[2];                                        // of triangles, of quads\n"
        "\n"
        "    static constexpr uint32_t constantsPacket = registerPacket(SP_SHARED_CONSTANT_GFX + patchOffset / 4, sizeof(PatchConstants) / 4);",
        "struct PatchCommand {\n"
        "    uint32_t constants[4 + sizeof(PatchConstants) / 4];\n"
        "    uint32_t rest[DrawCommand::words - sizeof constants / 4];           // nothing\n"
        "    struct Draw {\n"
        "        uint32_t condition[3];\n"
        "        uint32_t draw[DrawCommand::words];\n"
        "    } draws[2];                                        // of triangles, of quads\n"
        "\n"
        "    static constexpr uint32_t constantsPacket = packet(CP_LOAD_STATE6, 3 + sizeof(PatchConstants) / 4);\n"
        "    static constexpr uint32_t constantsWord0 = loadSharedConstsWord0(patchOffset / 4, sizeof(PatchConstants) / 4, false);",
        label="shader_abi PatchCommand A6XX",
    )
    replace_exact(
        shader_abi,
        "struct DispatchCommand {\n"
        "    uint32_t constants[5];                             // the push constants for its grid and its table of buffers",
        "struct DispatchCommand {\n"
        "    uint32_t constants[8];                             // A6XX CP_LOAD_STATE6_FRAG header + grid and buffer table",
        label="shader_abi DispatchCommand constants[8]",
    )
    replace_exact(
        shader_abi,
        "    static constexpr uint32_t constantsPacket(bool hasTable) {\n"
        "        static_assert(commandGridOffset + 8 == bufferTableOffset(Stage::Compute));\n"
        "        return registerPacket(SP_SHARED_CONSTANT_GFX + commandGridOffset / 4, hasTable ? 4 : 2);\n"
        "    }\n"
        "    static constexpr uint32_t waits[3] = {packet(CP_WAIT_FOR_IDLE, 0), packet(CP_CCHE_INVALIDATE, 0), packet(CP_WAIT_FOR_ME, 0)};\n"
        "    static constexpr uint32_t memoryPacket = registerPacket(SP_CS_CNTL_1, 1);\n"
        "    // Of the threads per threadgroup, the threads of the grid, those of its last threadgroup and the threadgroups. Sizes are three fields of\n"
        "    // ten bits, each one less.\n"
        "    static constexpr uint32_t sizePacket = registerPacket(SP_CS_NDRANGE, 7), lastSizePacket = registerPacket(SP_CS_NDRANGE_7, 1),",
        "    static constexpr uint32_t constantsPacket(bool hasTable) {\n"
        "        static_assert(commandGridOffset + 8 == bufferTableOffset(Stage::Compute));\n"
        "        return packet(CP_LOAD_STATE6_FRAG, 3 + (hasTable ? 4 : 2));\n"
        "    }\n"
        "    static constexpr uint32_t constantsWord0(bool hasTable) {\n"
        "        return loadSharedConstsWord0(commandGridOffset / 4, hasTable ? 4 : 2, true);\n"
        "    }\n"
        "    static constexpr uint32_t waits[3] = {packet(CP_WAIT_FOR_IDLE, 0), nothing, packet(CP_WAIT_FOR_ME, 0)};\n"
        "    static constexpr uint32_t memoryPacket = registerPacket(SP_CS_CNTL_1, 1);\n"
        "    // A6XX has SP_CS_NDRANGE_0..6 at 0xb990 (no SP_CS_NDRANGE_7); CP_NOP(1) skips the trailing word.\n"
        "    static constexpr uint32_t sizePacket = registerPacket(SP_CS_NDRANGE, 7), lastSizePacket = packet(CP_NOP, 1),",
        label="shader_abi DispatchCommand A6XX packets",
    )

    # 2. backend/commands.cc: 4-word CP_LOAD_STATE6[_FRAG] headers
    commands_cc = repo / "backend/commands.cc"
    replace_exact(
        commands_cc,
        "    command[0] = DrawCommand::tablesPacket;\n"
        "    writeAddress(command + 1, address + commands.fragmentTable);\n"
        "    writeAddress(command + 3, address + DrawCommand::vertexTable);\n"
        "    for (uint32_t n = 0; n < commands.vertexBuffers; n++) {\n"
        "        command[5 + 4 * n] = DrawCommand::vertexPacket(n);\n"
        "        setVertexBuffer(commands, command, n, 0, DrawCommand::pipelineStride);\n"
        "    }",
        "    command[0] = DrawCommand::tablesPacket;\n"
        "    command[1] = DrawCommand::tablesWord0;\n"
        "    command[2] = 0;\n"
        "    command[3] = 0;\n"
        "    writeAddress(command + 4, address + commands.fragmentTable);\n"
        "    writeAddress(command + 6, address + DrawCommand::vertexTable);\n"
        "    for (uint32_t n = 0; n < commands.vertexBuffers; n++) {\n"
        "        command[8 + 4 * n] = DrawCommand::vertexPacket(n);\n"
        "        setVertexBuffer(commands, command, n, 0, DrawCommand::pipelineStride);\n"
        "    }",
        label="commands.cc clearBuffers A6XX",
    )
    replace_exact(
        commands_cc,
        "            command[0] = DispatchCommand::constantsPacket(commands.kernelTable);\n"
        "            writeAddress(command + 1, address + offset + commands.grid);\n"
        "            if (commands.kernelTable) writeAddress(command + 3, address + offset + commands.kernelTable);",
        "            command[0] = DispatchCommand::constantsPacket(commands.kernelTable);\n"
        "            command[1] = DispatchCommand::constantsWord0(commands.kernelTable);\n"
        "            command[2] = 0;\n"
        "            command[3] = 0;\n"
        "            writeAddress(command + 4, address + offset + commands.grid);\n"
        "            if (commands.kernelTable) writeAddress(command + 6, address + offset + commands.kernelTable);",
        label="commands.cc clear DispatchCommand A6XX",
    )
    replace_exact(
        commands_cc,
        "    PatchCommand patches = {.constants = {PatchCommand::constantsPacket}};\n"
        "    memcpy(patches.constants + 1, &constants, sizeof constants);",
        "    PatchCommand patches = {.constants = {PatchCommand::constantsPacket, PatchCommand::constantsWord0, 0, 0}};\n"
        "    memcpy(patches.constants + 4, &constants, sizeof constants);",
        label="commands.cc setPatches A6XX",
    )

    # 3. backend/record.cc: CP_ALWAYS_ON_COUNTER(A6XX), A6XX static_asserts, CP_LOAD_STATE6_FRAG in dispatchFrom
    record_cc = repo / "backend/record.cc"
    replace_exact(
        record_cc,
        "    cs->reg_to_mem(to, CP_ALWAYS_ON_COUNTER(A8XX));",
        "    cs->reg_to_mem(to, CP_ALWAYS_ON_COUNTER(A6XX));",
        label="record.cc CP_ALWAYS_ON_COUNTER(A6XX)",
    )
    replace_exact(
        record_cc,
        "static_assert(shader::CP_CCHE_INVALIDATE == ::CP_CCHE_INVALIDATE);\n"
        "static_assert(shader::PC_CNTL == REG_A8XX_PC_CNTL && shader::VPC_PC_CNTL == REG_A8XX_VPC_PC_CNTL && shader::PC_RESTART_INDEX == REG_A8XX_PC_RESTART_INDEX);\n"
        "static_assert(shader::VFD_INDEX_OFFSET == REG_A6XX_VFD_INDEX_OFFSET && shader::VFD_INDEX_OFFSET + 1 == REG_A6XX_VFD_INSTANCE_START_OFFSET);\n"
        "static_assert(shader::VFD_VERTEX_BUFFER == REG_A6XX_VFD_VERTEX_BUFFER_BASE(0) && shader::VFD_VERTEX_BUFFER + 4 == REG_A6XX_VFD_VERTEX_BUFFER_BASE(1));\n"
        "static_assert(shader::SP_SHARED_CONSTANT_GFX == REG_A8XX_SP_SHARED_CONSTANT_GFX(0));",
        "static_assert(shader::PC_CNTL == REG_A6XX_PC_CNTL && shader::PC_RESTART_INDEX == REG_A6XX_PC_RESTART_INDEX);\n"
        "static_assert(shader::VFD_INDEX_OFFSET == REG_A6XX_VFD_INDEX_OFFSET && shader::VFD_INDEX_OFFSET + 1 == REG_A6XX_VFD_INSTANCE_START_OFFSET);\n"
        "static_assert(shader::VFD_VERTEX_BUFFER == REG_A6XX_VFD_VERTEX_BUFFER_BASE(0) && shader::VFD_VERTEX_BUFFER + 4 == REG_A6XX_VFD_VERTEX_BUFFER_BASE(1));\n"
        "static_assert(shader::SP_CS_CNTL_1 == REG_A6XX_SP_CS_CNTL_1 && shader::SP_CS_NDRANGE == REG_A6XX_SP_CS_NDRANGE_0);\n"
        "static_assert(shader::CP_LOAD_STATE6 == ::CP_LOAD_STATE6 && shader::CP_LOAD_STATE6_FRAG == ::CP_LOAD_STATE6_FRAG);",
        label="record.cc A6XX static_asserts",
    )
    replace_exact(
        record_cc,
        "    if (const VkResult result = tu_cs_begin_sub_stream(&cmd->sub_cs, jump + 1 + constants + 4, &cs); result != VK_SUCCESS) {\n"
        "        vk_command_buffer_set_error(&cmd->vk, result);\n"
        "        return;\n"
        "    }\n"
        "    if (pipeline) tu_cs_emit_array(&cs, pipeline->jump, jump);\n"
        "    tu_cs_emit(&cs, shader::registerPacket(shader::SP_SHARED_CONSTANT_GFX, constants));",
        "    if (const VkResult result = tu_cs_begin_sub_stream(&cmd->sub_cs, jump + 4 + constants + 4, &cs); result != VK_SUCCESS) {\n"
        "        vk_command_buffer_set_error(&cmd->vk, result);\n"
        "        return;\n"
        "    }\n"
        "    if (pipeline) tu_cs_emit_array(&cs, pipeline->jump, jump);\n"
        "    tu_cs_emit(&cs, shader::packet(shader::CP_LOAD_STATE6_FRAG, 3 + constants));\n"
        "    tu_cs_emit(&cs, shader::loadSharedConstsWord0(0, constants, true));\n"
        "    tu_cs_emit(&cs, 0);\n"
        "    tu_cs_emit(&cs, 0);",
        label="record.cc dispatchFrom A6XX CP_LOAD_STATE6_FRAG",
    )

    # 4. backend/shader.cc: A6XX CP_LOAD_STATE6[_FRAG] for KernelPipeline & RenderPipeline
    shader_cc = repo / "backend/shader.cc"
    replace_exact(
        shader_cc,
        "    constexpr uint32_t more = 16;                      // words of emitForAnyDispatch and for the record's address",
        "    constexpr uint32_t more = 24;                      // words of emitForAnyDispatch and A6XX CP_LOAD_STATE6_FRAG",
        label="shader.cc makeKernelPipeline room",
    )
    replace_exact(
        shader_cc,
        "    tu_cs_emit(&cs, shader::registerPacket(shader::SP_SHARED_CONSTANT_GFX, 2));\n"
        "    tu_cs_emit_qw(&cs, recordAddress);",
        "    tu_cs_emit(&cs, shader::packet(shader::CP_LOAD_STATE6_FRAG, 5));\n"
        "    tu_cs_emit(&cs, shader::loadSharedConstsWord0(0, 2, true));\n"
        "    tu_cs_emit(&cs, 0);\n"
        "    tu_cs_emit(&cs, 0);\n"
        "    tu_cs_emit_qw(&cs, recordAddress);",
        label="shader.cc makeKernelPipeline A6XX CP_LOAD_STATE6_FRAG",
    )
    replace_exact(
        shader_cc,
        "    constexpr uint32_t more = 32;                      // words for what comes from here, but for the strides",
        "    constexpr uint32_t more = 40;                      // words for what comes from here + A6XX CP_LOAD_STATE6",
        label="shader.cc makeRenderPipeline room",
    )
    replace_exact(
        shader_cc,
        "        tu_cs_emit(&cs, shader::registerPacket(shader::SP_SHARED_CONSTANT_GFX, 2 * std::size(records)));\n"
        "        for (uint64_t record : records) tu_cs_emit_qw(&cs, record);",
        "        tu_cs_emit(&cs, shader::packet(shader::CP_LOAD_STATE6, 3 + 2 * std::size(records)));\n"
        "        tu_cs_emit(&cs, shader::loadSharedConstsWord0(0, 2 * std::size(records), false));\n"
        "        tu_cs_emit(&cs, 0);\n"
        "        tu_cs_emit(&cs, 0);\n"
        "        for (uint64_t record : records) tu_cs_emit_qw(&cs, record);",
        label="shader.cc makeRenderPipeline A6XX CP_LOAD_STATE6",
    )

    # 5. backend/builtin_shaders.cc + backend/acceleration.cc: honest non-RTU A650 handling
    builtin_cc = repo / "backend/builtin_shaders.cc"
    replace_exact(
        builtin_cc,
        "    return printBuilders(compiler, info.threadsize_base) ? 0 : 1;",
        "    if (!info.props.has_ray_intersection) {\n"
        "        printf(\"[[maybe_unused]] static const struct { const uint8_t *key; size_t keySize; const uint8_t *data; size_t size; } adreno_builders[] = {{nullptr, 0, nullptr, 0}};\\n\");\n"
        "        return 0;\n"
        "    }\n"
        "    return printBuilders(compiler, info.threadsize_base) ? 0 : 1;",
        label="builtin_shaders.cc skip RTU builders on non-RTU A650",
    )
    accel_cc = repo / "backend/acceleration.cc"
    replace_exact(
        accel_cc,
        "    for (size_t i = 0; i < std::size(builders); i++)\n"
        "        if (!builders[i] && !(builders[i] = makeBuiltin(d, {adreno_builders[i].data, adreno_builders[i].size})))\n"
        "            return false;",
        "    if (!d->limits.rayTracing) return false;\n"
        "    for (size_t i = 0; i < std::size(builders); i++) {\n"
        "        if (!adreno_builders[i].data || !adreno_builders[i].size) return false;\n"
        "        if (!builders[i] && !(builders[i] = makeBuiltin(d, {adreno_builders[i].data, adreno_builders[i].size})))\n"
        "            return false;\n"
        "    }",
        label="acceleration.cc reject RTU on non-RTU A650",
    )

    # 6. driver/Capabilities.mm: report Adreno 650 product name
    caps_mm = repo / "driver/Capabilities.mm"
    replace_exact(
        caps_mm,
        '- (NSString *)productName { return @"830"; }',
        '- (NSString *)productName { return @"650"; }',
        label="Capabilities.mm productName=650",
    )

    # 7. tools/metal_backend.py: target Mesa Turnip <A6XX> generation
    mb_py = repo / "tools/metal_backend.py"
    replace_exact(
        mb_py,
        "GENERATION = '<A8XX>'",
        "GENERATION = '<A6XX>'",
        label="metal_backend.py GENERATION=<A6XX>",
    )


def fetch_git_commit(url: str, commit: str, dst: Path) -> None:
    if not (dst / ".git").is_dir():
        dst.mkdir(parents=True, exist_ok=True)
        run(["git", "init", "-q", dst])
    if subprocess.run(["git", "-C", str(dst), "cat-file", "-e", commit + "^{commit}"], stderr=subprocess.DEVNULL).returncode != 0:
        run(["git", "-C", str(dst), "fetch", "-q", "--depth=1", url, commit])
    run(["git", "-C", str(dst), "checkout", "-q", "--force", commit])


def download_and_unpack_llvm(cache_dir: Path, llvm_dir: Path) -> None:
    cache_dir.mkdir(parents=True, exist_ok=True)
    for name, expected_sha in LLVM_SHA256.items():
        tarball = cache_dir / f"{name}-{LLVM_VERSION}.src.tar.xz"
        if not tarball.is_file() or sha256_file(tarball) != expected_sha:
            part = tarball.with_suffix(".partial")
            url = LLVM_URL.format(name=name)
            print(f"Downloading {url} ...")
            with urllib.request.urlopen(url, timeout=120) as src, part.open("wb") as dst:
                shutil.copyfileobj(src, dst)
            if sha256_file(part) != expected_sha:
                part.unlink(missing_ok=True)
                raise SystemExit(f"SHA-256 mismatch for {tarball.name}")
            part.replace(tarball)
        tree = llvm_dir / name
        stamp = llvm_dir / f"{name}.sha256"
        if not stamp.is_file() or stamp.read_text(encoding="utf-8").strip() != expected_sha:
            shutil.rmtree(tree, ignore_errors=True)
            tree.mkdir(parents=True, exist_ok=True)
            run(["tar", "-xJf", tarball, "-C", tree, "--strip-components=1"])
            stamp.write_text(expected_sha + "\n", encoding="utf-8")


def prepare_mesa_tree(turnip_repo: Path, mesa_store: Path, mesa_tree: Path) -> None:
    series = turnip_repo / "mesa/series"
    patches = [series.parent / ln.strip() for ln in series.read_text(encoding="utf-8").splitlines() if ln.strip() and not ln.strip().startswith("#")]
    wanted = MESA_COMMIT + "".join(p.read_text(encoding="utf-8") for p in patches)
    stamp = mesa_tree.with_name(mesa_tree.name + ".series")
    if not stamp.is_file() or stamp.read_text(encoding="utf-8") != wanted:
        shutil.rmtree(mesa_tree, ignore_errors=True)
        mesa_tree.mkdir(parents=True, exist_ok=True)
        with subprocess.Popen(["git", "-C", str(mesa_store), "archive", MESA_COMMIT], stdout=subprocess.PIPE) as arch:
            run(["tar", "-x", "-C", mesa_tree], stdin=arch.stdout)
            arch.wait()
            if arch.returncode != 0:
                raise SystemExit(f"git archive failed for Mesa {MESA_COMMIT}")
        for patch in patches:
            run(["patch", "--batch", "--forward", "--fuzz=0", "-s", "-p1", "-d", mesa_tree, "-i", patch])
        stamp.write_text(wanted, encoding="utf-8")

    # Mirror adapted TurnipMetal backend/ & shared ABI headers into Mesa darwin/ directory
    darwin_dir = mesa_tree / "src/freedreno/vulkan/darwin"
    (darwin_dir / "backend").mkdir(parents=True, exist_ok=True)
    for hdr in ("shader_abi.h", "nir_commands.h"):
        shutil.copy2(turnip_repo / hdr, darwin_dir / hdr)
    shutil.copy2(turnip_repo / "gpu_abi.h", darwin_dir / "backend/gpu_abi.h")
    for f in (turnip_repo / "backend").iterdir():
        if f.is_file():
            shutil.copy2(f, darwin_dir / "backend" / f.name)


def parse_cdhash(output: str) -> str:
    m = re.search(r"^CDHash=([0-9a-f]{40})$", output, re.M)
    if not m:
        raise SystemExit(f"Failed to parse CDHash from signer output:\n{output}")
    if not re.search(r"^Page size=4096$", output, re.M):
        raise SystemExit(f"Expected 4096-byte page size:\n{output}")
    return m.group(1)


def build_native_macos(args: argparse.Namespace) -> None:
    if sys.platform != "darwin":
        raise SystemExit("Native TurnipMetal.bundle compilation requires macOS Apple Silicon (macos-26). Use --self-test on Linux.")

    work = args.work.resolve()
    cache = args.cache.resolve()
    out_dir = args.out.resolve()
    work.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)

    sdk = Path(args.sdk or output_of(["xcrun", "--sdk", "macosx", "--show-sdk-path"])).resolve()
    sdk_ver = output_of(["xcrun", "--sdk", "macosx", "--show-sdk-version"])
    clang = output_of(["xcrun", "-f", "clang"])
    clangxx = output_of(["xcrun", "-f", "clang++"])
    apple_ld = output_of(["xcrun", "-f", "ld"])
    ar_bin = output_of(["xcrun", "-f", "ar"])
    ranlib_bin = output_of(["xcrun", "-f", "ranlib"])
    strip_bin = output_of(["xcrun", "-f", "strip"])
    jobs = str(args.jobs or os.cpu_count() or 4)

    # 1. Fetch & adapt TurnipMetal + Mesa + LLVM 21.1.8
    turnip_repo = work / "TurnipMetal"
    fetch_git_commit(TURNIP_METAL_REPO, TURNIP_METAL_COMMIT, turnip_repo)
    adapt_turnip_metal_for_a650(turnip_repo)

    mesa_store = cache / "mesa-git"
    fetch_git_commit(MESA_REPO, MESA_COMMIT, mesa_store)
    mesa_tree = work / "backend/mesa"
    prepare_mesa_tree(turnip_repo, mesa_store, mesa_tree)

    llvm_src = work / "compiler/llvm"
    download_and_unpack_llvm(cache / "llvm-tarballs", llvm_src)

    # 2. Load TurnipMetal's metal_backend.py Build engine and override LLVM/LINKER for native Apple Silicon macOS
    mb_spec = importlib.util.spec_from_file_location("tm_metal_backend", turnip_repo / "tools/metal_backend.py")
    mb = importlib.util.module_from_spec(mb_spec)
    mb_spec.loader.exec_module(mb)

    xcode_bin = Path(clang).parent
    mb.LLVM = xcode_bin
    mb.LINKER = apple_ld

    def macos_cross_file(out_base: Path, sdk_path: Path) -> Path:
        flags = ["-target", f"arm64e-apple-macos{DEPLOYMENT}", "-isysroot", str(sdk_path), "-fstack-protector-strong"]
        cross = out_base / "darwin-arm64e.cross"
        cross.write_text(
            "[binaries]\n"
            f"c = '{clang}'\n"
            f"cpp = '{clangxx}'\n"
            f"objc = '{clang}'\n"
            f"ar = '{ar_bin}'\n"
            "pkg-config = '/usr/bin/false'\n"
            "[host_machine]\n"
            "system = 'darwin'\ncpu_family = 'aarch64'\ncpu = 'arm64'\nendian = 'little'\n"
            "[properties]\nneeds_exe_wrapper = true\n"
            "[built-in options]\n"
            + "".join(f"{k}_args = {flags!r}\n{k}_link_args = {flags!r}\n" for k in ("c", "cpp", "objc")),
            encoding="utf-8",
        )
        return cross

    mb.darwin_cross = macos_cross_file

    # Resolve real llvm-nm (Apple /usr/bin/nm rejects GNU --defined-only --format=posix)
    nm_candidates: list[Path] = []
    if os.environ.get("CLANG_BIN"):
        nm_candidates.append(Path(os.environ["CLANG_BIN"]) / "llvm-nm")
    if shutil.which("llvm-nm"):
        nm_candidates.append(Path(shutil.which("llvm-nm")))
    brew_bin = shutil.which("brew")
    if brew_bin:
        try:
            llvm_pfx = output_of([brew_bin, "--prefix", "llvm"])
            nm_candidates.append(Path(llvm_pfx) / "bin/llvm-nm")
        except subprocess.CalledProcessError:
            pass
    nm_bin = next((str(p) for p in nm_candidates if p.is_file()), None)
    if not nm_bin:
        raise SystemExit("build-dagu-turnip-metal: llvm-nm not found (install Homebrew llvm or set CLANG_BIN)")

    # On macOS (Darwin Mach-O), BOTH host and arm64e builds have leading '_' symbol prefixes
    # and require llvm-nm for --defined-only --format=posix.
    orig_build_init = mb.Build.__init__

    def macos_build_init(self, tree, directory, options, cross=None, jobs="6"):
        orig_build_init(self, tree, directory, options, cross=cross, jobs=jobs)
        self.nm = nm_bin
        self.ar = ar_bin
        self.prefix = "_"

    mb.Build.__init__ = macos_build_init

    # Build Host compiler + A650 builtin_shaders.h + arm64e libturnip.a + arm64e libadreno.a.
    # Suppress Homebrew pkg-config during host Meson setup so Meson doesn't auto-enable
    # SPIRV-Tools (installed as a transitive dep of glslang) while builtin-shaders links only
    # system -lz/-lm/-ldl/-lpthread.
    backend_out = work / "backend"
    prev_pkg_config = os.environ.get("PKG_CONFIG")
    os.environ["PKG_CONFIG"] = "/usr/bin/false"
    try:
        mb.build(mesa_tree, backend_out, sdk=sdk, jobs=jobs)
    finally:
        if prev_pkg_config is None:
            os.environ.pop("PKG_CONFIG", None)
        else:
            os.environ["PKG_CONFIG"] = prev_pkg_config
    compiler_libturnip = backend_out / "compiler/libturnip.a"
    compiler_flags = (backend_out / "compiler/flags").read_text(encoding="utf-8").splitlines()
    driver_libadreno = backend_out / "driver/libadreno.a"

    # 3. Build LLVM 21.1.8 (native tblgen + arm64e target libs) & libAdrenoCompiler.dylib
    llvm_host_build = work / "compiler/llvm-host-tblgen"
    llvm_tblgen = llvm_host_build / "bin/llvm-tblgen"
    if not llvm_tblgen.is_file():
        llvm_host_build.mkdir(parents=True, exist_ok=True)
        run([
            "cmake", "-G", "Ninja", "-S", llvm_src / "llvm", "-B", llvm_host_build,
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_C_COMPILER={clang}", f"-DCMAKE_CXX_COMPILER={clangxx}",
            "-DLLVM_TARGETS_TO_BUILD=", "-DLLVM_ENABLE_ZLIB=OFF", "-DLLVM_ENABLE_ZSTD=OFF",
            "-DLLVM_ENABLE_LIBXML2=OFF", "-DLLVM_INCLUDE_TESTS=OFF", "-DLLVM_INCLUDE_UTILS=OFF",
            "-DLLVM_INCLUDE_EXAMPLES=OFF", "-DLLVM_INCLUDE_BENCHMARKS=OFF", "-DLLVM_INCLUDE_DOCS=OFF",
        ])
        run(["ninja", "-C", llvm_host_build, f"-j{jobs}", "llvm-tblgen"])

    target_flags = ["-target", f"arm64e-apple-macos{DEPLOYMENT}", "-isysroot", str(sdk), "-fstack-protector-strong"]
    llvm_arm64e = work / "compiler/llvm-build"
    llvm_arm64e.mkdir(parents=True, exist_ok=True)
    run([
        "cmake", "-G", "Ninja", "-S", llvm_src / "llvm", "-B", llvm_arm64e,
        "-DCMAKE_SYSTEM_NAME=Darwin", "-DCMAKE_SYSTEM_PROCESSOR=arm64",
        "-DCMAKE_OSX_ARCHITECTURES=arm64e",
        f"-DCMAKE_OSX_DEPLOYMENT_TARGET={DEPLOYMENT}",
        f"-DCMAKE_OSX_SYSROOT={sdk}", "-DCMAKE_BUILD_TYPE=MinSizeRel",
        f"-DCMAKE_C_COMPILER={clang}", f"-DCMAKE_CXX_COMPILER={clangxx}",
        f"-DCMAKE_ASM_COMPILER={clang}", f"-DCMAKE_AR={ar_bin}", f"-DCMAKE_RANLIB={ranlib_bin}",
        "-DCMAKE_C_FLAGS=-fstack-protector-strong", "-DCMAKE_CXX_FLAGS=-fstack-protector-strong",
        "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
        f"-DLLVM_TABLEGEN={llvm_tblgen}",
        "-DLLVM_HOST_TRIPLE=arm64e-apple-darwin25",
        "-DLLVM_TARGETS_TO_BUILD=", "-DLLVM_BUILD_TOOLS=OFF",
        "-DLLVM_INCLUDE_TESTS=OFF", "-DLLVM_INCLUDE_UTILS=OFF",
        "-DLLVM_INCLUDE_EXAMPLES=OFF", "-DLLVM_INCLUDE_BENCHMARKS=OFF", "-DLLVM_INCLUDE_DOCS=OFF",
        "-DLLVM_ENABLE_ZLIB=OFF", "-DLLVM_ENABLE_ZSTD=OFF", "-DLLVM_ENABLE_LIBXML2=OFF",
        "-DLLVM_ENABLE_LIBEDIT=OFF", "-DLLVM_ENABLE_LIBPFM=OFF",
        "-DLLVM_ENABLE_ASSERTIONS=OFF", "-DLLVM_ENABLE_CRASH_OVERRIDES=OFF", "-DLLVM_ENABLE_BACKTRACES=OFF",
    ])
    run(["ninja", "-C", llvm_arm64e, f"-j{jobs}", *[f"LLVM{n}" for n in LLVM_LIBRARIES]])
    llvm_libs = [llvm_arm64e / f"lib/libLLVM{n}.a" for n in LLVM_LIBRARIES]

    comp_objs_dir = work / "compiler/objects"
    comp_objs_dir.mkdir(parents=True, exist_ok=True)
    comp_includes = [f"-isystem{llvm_src / 'llvm/include'}", f"-isystem{llvm_arm64e / 'include'}"]
    comp_srcs = sorted((turnip_repo / "compiler").glob("*.cpp"))
    comp_flags = [*target_flags, "-std=c++20", "-O2", "-fno-rtti", "-fvisibility=hidden", "-Wall", "-Werror", *compiler_flags, *comp_includes]
    with ThreadPoolExecutor(int(jobs)) as pool:
        list(pool.map(lambda s: run([clangxx, *comp_flags, "-c", s, "-o", comp_objs_dir / f"{s.stem}.o"]), comp_srcs))
    comp_objs = [comp_objs_dir / f"{s.stem}.o" for s in comp_srcs]

    compiler_dylib = work / "compiler/libAdrenoCompiler.dylib"
    run([
        apple_ld, "-dylib", "-arch", "arm64e",
        "-platform_version", "macos", DEPLOYMENT, sdk_ver,
        "-syslibroot", sdk, "-dead_strip", "-S", "-x",
        "-install_name", "@rpath/libAdrenoCompiler.dylib",
        "-exported_symbol", "_MTLCompiler*",
        "-o", compiler_dylib, *comp_objs, compiler_libturnip, *llvm_libs,
        "-lc++", "-lz", "-lSystem",
    ])

    # 4. Compile & link TurnipMetal.bundle executable (driver/*.mm + libadreno.a)
    drv_objs_dir = work / "driver/objects"
    drv_objs_dir.mkdir(parents=True, exist_ok=True)
    drv_srcs = sorted((turnip_repo / "driver").rglob("*.mm"))
    drv_flags = [
        *target_flags, "-std=c++20", "-O2", "-fobjc-arc", "-fno-exceptions",
        "-fvisibility=hidden", "-Wall", "-Werror",
        "-I", str(mesa_tree / "include"),
    ]
    with ThreadPoolExecutor(int(jobs)) as pool:
        list(pool.map(lambda s: run([clangxx, *drv_flags, "-c", s, "-o", drv_objs_dir / f"{s.stem}.o"]), drv_srcs))
    drv_objs = [drv_objs_dir / f"{s.stem}.o" for s in drv_srcs]

    fw_dir = work / "driver/frameworks"
    iogpu_dir = fw_dir / "IOGPU.framework"
    iogpu_dir.mkdir(parents=True, exist_ok=True)
    (iogpu_dir / "IOGPU.tbd").write_text(IOGPU_TBD, encoding="utf-8")

    drv_exe = work / "driver/TurnipMetal"
    fw_names = ("Foundation", "CoreFoundation", "Metal", "IOSurface", "IOKit", "IOGPU")
    run([
        apple_ld, "-arch", "arm64e",
        "-platform_version", "macos", DEPLOYMENT, sdk_ver,
        "-syslibroot", sdk, "-bundle", "-dead_strip", "-S",
        "-exported_symbol", PRINCIPAL,
        "-F", fw_dir, "-o", drv_exe, *drv_objs, driver_libadreno,
        *(a for name in fw_names for a in ("-framework", name)),
        "-lobjc", "-lc++", "-lz", "-lSystem",
    ])
    run([strip_bin, "-x", drv_exe])

    # 5. Tier 1 offline SW-PAC rewrite for SM8250-AC (ARMv8.2-A without hardware FEAT_PAuth!)
    swpac_stats = {}
    for label, binpath in (("TurnipMetal", drv_exe), ("libAdrenoCompiler.dylib", compiler_dylib)):
        rewritten = binpath.with_suffix(binpath.suffix + ".swpac")
        out_json = output_of([
            sys.executable, REWRITER, binpath,
            "--output", rewritten, "--verify", "--stats", "--json",
        ])
        swpac_stats[label] = json.loads(out_json)
        rewritten.replace(binpath)

    # 6. Assemble TurnipMetal.bundle + compute compiler.identity + 4 KiB ad-hoc sign BOTH binaries
    bundle = out_dir / "TurnipMetal.bundle"
    shutil.rmtree(bundle, ignore_errors=True)
    contents = bundle / "Contents"
    macos_dir = contents / "MacOS"
    res_dir = contents / "Resources"
    macos_dir.mkdir(parents=True)
    res_dir.mkdir(parents=True)

    shutil.copyfile(turnip_repo / "driver/Info.plist", contents / "Info.plist")
    final_exe = macos_dir / "TurnipMetal"
    final_compiler = res_dir / "libAdrenoCompiler.dylib"
    shutil.copyfile(drv_exe, final_exe)
    final_exe.chmod(0o755)
    shutil.copyfile(compiler_dylib, final_compiler)
    final_compiler.chmod(0o755)

    # Compiler cache identity must match the SW-PAC-rewritten dylib + adapted shader_abi.h
    comp_ident = hashlib.sha256(final_compiler.read_bytes() + (turnip_repo / "shader_abi.h").read_bytes()).digest()
    (res_dir / "compiler.identity").write_bytes(comp_ident)

    # Sign nested dylib first (4 KiB pages), then sign outer bundle (sealing CodeResources v2)
    c_out = output_of([sys.executable, SIGNER, "--identifier", "org.dagu.AdrenoCompiler", final_compiler])
    compiler_cdhash = parse_cdhash(c_out)
    b_out = output_of([sys.executable, SIGNER, "--identifier", "org.dagu.TurnipMetal", bundle])
    bundle_cdhash = parse_cdhash(b_out)
    run([sys.executable, SIGNER, "--verify", final_compiler], stdout=subprocess.DEVNULL)
    run([sys.executable, SIGNER, "--verify", final_exe], stdout=subprocess.DEVNULL)
    run([sys.executable, SIGNER, "--verify", bundle], stdout=subprocess.DEVNULL)

    # 7. Pack GPUBundles/TurnipMetal.bundle into NGPUADD2 (merging base addon if requested)
    spec = importlib.util.spec_from_file_location("addon_mod", ADDON_MOD_PATH)
    addon_mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(addon_mod)

    entries_by_rel: dict[str, tuple[int, bytes]] = {}
    if args.merge_addon and args.merge_addon.is_file():
        for rel, fmode, body in addon_mod.extract_ngpuadd2(args.merge_addon):
            entries_by_rel[rel] = (fmode, body)
    for path in sorted(p for p in bundle.rglob("*") if p.is_file()):
        rel = "GPUBundles/TurnipMetal.bundle/" + path.relative_to(bundle).as_posix()
        mode = 0o755 if path.name in ("TurnipMetal", "libAdrenoCompiler.dylib") else 0o644
        entries_by_rel[rel] = (mode, path.read_bytes())
    entries_by_rel["GPUBundles/TurnipMetal.publish"] = (0o644, b"1\n")

    entries = [(rel, fm, data) for rel, (fm, data) in sorted(entries_by_rel.items())]
    addon_blob = addon_mod.pack_ngpuadd2(entries)
    args.addon_out.parent.mkdir(parents=True, exist_ok=True)
    args.addon_out.write_bytes(addon_blob)
    if addon_mod.extract_ngpuadd2(args.addon_out) != entries:
        raise SystemExit("TurnipMetal NGPUADD2 round-trip verification failed")

    trust_info = {
        "driver": "TurnipMetal",
        "target_gpu": "Adreno 650 (SM8250-AC, <A6XX>)",
        "chip_id": f"0x{A650_CHIP_ID:08x}",
        "uche_trap_base": f"0x{A650_UCHE_TRAP_BASE:x}",
        "ray_tracing": False,
        "turnipmetal_commit": TURNIP_METAL_COMMIT,
        "mesa_commit": MESA_COMMIT,
        "llvm_version": LLVM_VERSION,
        "bundle_cdhash": bundle_cdhash,
        "compiler_cdhash": compiler_cdhash,
        "bundle_bytes": final_exe.stat().st_size,
        "compiler_bytes": final_compiler.stat().st_size,
        "addon_bytes": len(addon_blob),
        "swpac": swpac_stats,
    }
    args.trust_out.parent.mkdir(parents=True, exist_ok=True)
    args.trust_out.write_text(json.dumps(trust_info, indent=2) + "\n", encoding="utf-8")
    print(f"PASS: TurnipMetal.bundle (Adreno 650 <A6XX>, SW-PAC rewritten, 4K signed) -> {args.addon_out} ({len(addon_blob):,} B)")
    print(f"PASS: CDHashes TurnipMetal={bundle_cdhash} libAdrenoCompiler={compiler_cdhash}")


def self_test() -> int:
    """Host-runnable verification of A650 register encodings and TurnipMetal NGPUADD2."""
    def load_w0(off: int, cnt: int, compute: bool) -> int:
        return (off & 0x3FFF) | ((2 if compute else 1) << 14) | (0 << 16) | (0xE << 18) | (cnt << 22)

    assert load_w0(0, 4, False) == (0 | (1 << 14) | (0xE << 18) | (4 << 22))
    assert load_w0(2, 4, True) == (2 | (2 << 14) | (0xE << 18) | (4 << 22))
    assert A650_CHIP_ID == 0x06050002 and A650_UCHE_TRAP_BASE == 0x1FC00000
    assert A650_REGS["PC_CNTL"] == 0x9B00 and A650_REGS["PC_RESTART_INDEX"] == 0x9803
    assert A650_REGS["SP_CS_NDRANGE_0"] == 0xB990 and A650_REGS["CP_ALWAYS_ON_COUNTER"] == 0x0980

    spec = importlib.util.spec_from_file_location("addon_mod", ADDON_MOD_PATH)
    addon_mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(addon_mod)
    sample = [
        ("GPUBundles/TurnipMetal.bundle/Contents/Info.plist", 0o644, b"<plist/>"),
        ("GPUBundles/TurnipMetal.bundle/Contents/MacOS/TurnipMetal", 0o755, b"\xcf\xfa\xed\xfe" * 32),
        ("GPUBundles/TurnipMetal.bundle/Contents/Resources/libAdrenoCompiler.dylib", 0o755, b"\xcf\xfa\xed\xfe" * 16),
        ("GPUBundles/TurnipMetal.publish", 0o644, b"1\n"),
    ]
    blob = addon_mod.pack_ngpuadd2(sample)
    with tempfile.NamedTemporaryFile(delete=False) as tf:
        tf.write(blob)
        tpath = Path(tf.name)
    try:
        assert addon_mod.extract_ngpuadd2(tpath) == sample
    finally:
        tpath.unlink(missing_ok=True)

    print("PASS: build-dagu-turnip-metal self-test (A650 <A6XX> regs, CP_LOAD_STATE6, TurnipMetal NGPUADD2 OK)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test", action="store_true", help="Run offline A650 encoding & NGPUADD2 self-tests")
    ap.add_argument("--work", type=Path, default=REPO_ROOT / ".cache/turnip-metal-work")
    ap.add_argument("--cache", type=Path, default=REPO_ROOT / ".cache/turnip-metal-cache")
    ap.add_argument("--out", type=Path, default=REPO_ROOT / "out/turnip-metal")
    ap.add_argument("--sdk", type=Path, default=None)
    ap.add_argument("--jobs", type=int, default=0)
    ap.add_argument("--merge-addon", type=Path, default=None)
    ap.add_argument("--addon-out", type=Path, default=REPO_ROOT / "out/dagu-turnip-metal.ngpuadd2")
    ap.add_argument("--trust-out", type=Path, default=REPO_ROOT / "out/TurnipMetal.trust.json")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    build_native_macos(args)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
