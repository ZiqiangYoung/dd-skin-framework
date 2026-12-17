#pragma once

#include <stdint.h>

// Layout shared by the Steam and NoSteam Win64 builds. Offsets and strides
// are in bytes. The offline scanner also runs outside the Windows process.

// ResourceManager and LOADINGTHREAD_Build include the NUL in the resource
// path limit. Vector512::PushBack copies an entire palette directory.
enum { DD_ABI_RESOURCE_CAP = 256, DD_ABI_DIRECTORY_CAP = 512 };

// Game vectors store three consecutive Win64 pointers (begin, end, cap).
enum {
    DD_ABI_WIN64_POINTER_SIZE = sizeof(uint64_t),
    DD_ABI_VECTOR_BEGIN = 0x00,
    DD_ABI_VECTOR_END = DD_ABI_WIN64_POINTER_SIZE,
    DD_ABI_VECTOR_CAP = 2 * DD_ABI_WIN64_POINTER_SIZE
};

// Darkest's active applied_ugcs vector. Each entry is looked up in the
// UGC manager before the resulting mod's inline root is passed to Storage.
enum {
    DD_ABI_APPLIED_UGCS = 0x950, DD_ABI_APPLIED_UGC_SIZE = 0xc0,
    DD_ABI_MOD_ROOT = 0x20
};

// StorageAddAlternateDirectoryCommand copies the root into a shorter
// buffer than the path stored by the device. The tree is a pointer.
enum {
    DD_ABI_ADD_CMD_DEVICE_ID = 0x10, DD_ABI_ADD_CMD_VFS_TREE = 0x18,
    DD_ABI_ADD_CMD_ROOT = 0x20, DD_ABI_ADD_CMD_ROOT_CAP = 0x100
};

// StorageDevice fields and byte offsets from the start of its vtable.
enum {
    DD_ABI_STORAGE_DEVICE_ALT_DIRS = 0x08, DD_ABI_STORAGE_DEVICE_NAME = 0x20,
    DD_ABI_STORAGE_VT_GET_FILE_SIZE = 0x20, DD_ABI_STORAGE_VT_FIND_FILES = 0x48
};

// alt_dirs stores entries by value. The path is inline char[512]. Without
// a tree, enumeration uses the optional device or the owning StorageDevice.
// The root node is embedded in the tree. Lookup returns a file record.
enum {
    DD_ABI_ALT_DIR_PATH = 0x00, DD_ABI_ALT_DIR_VFS_TREE = 0x200,
    DD_ABI_ALT_DIR_DEVICE = 0x208, DD_ABI_ALT_DIR_SIZE = 0x210,
    DD_ABI_VFS_TREE_ROOT = 0x200, DD_ABI_VFS_FILE_SIZE = 0x00
};

// ResolveFile writes two inline char[512] paths (request without '>', then
// selected device path), a char[64] device name and a uint32_t byte count.
enum {
    DD_ABI_RESOLVE_REQUEST_PATH = 0x00, DD_ABI_RESOLVE_DEVICE_PATH = 0x200,
    DD_ABI_RESOLVE_DEVICE_NAME = 0x400, DD_ABI_RESOLVE_DEVICE_CAP = 0x40,
    DD_ABI_RESOLVE_FILE_SIZE = 0x440,
    DD_ABI_RESOLVE_RESULT_SIZE = DD_ABI_RESOLVE_FILE_SIZE + sizeof(uint32_t)
};

// ActorClass fields used in resource loading, UI previews and combat FX.
enum {
    // Networked classes can suffix CLASS_ID. SetupDeadHero uses the base ID.
    DD_ABI_CLASS_ID = 0x08, DD_ABI_CLASS_BASE_ID = 0x48, DD_ABI_CLASS_HASH = 0xd4,
    DD_ABI_CLASS_ANIM = 0xe0, DD_ABI_CLASS_FX = 0xf8, DD_ABI_CLASS_SHARED = 0x240,
    // Both attack zooms add the skill's target offset to this float[2].
    DD_ABI_CLASS_DEFENDING_AREA_POS_OFFSET = 0x258,
    // act_out_display stores three inline char[64] names before the sound.
    DD_ABI_CLASS_ACT_OUT_ANIM = 0x3c8, DD_ABI_CLASS_ACT_OUT_FX = 0x408,
    DD_ABI_CLASS_ACT_OUT_TARGCHESTFX = 0x448,
    DD_ABI_CLASS_ANIM_PATHS = 0x5b0, DD_ABI_CLASS_FX_PATHS = 0x5c8,
    DD_ABI_CLASS_PALETTES = 0x5e0, DD_ABI_CLASS_ROOT = 0x9f8, DD_ABI_CLASS_MODES = 0xb38
};

// Actor fields used for sprite changes, palette changes and combat FX.
enum {
    DD_ABI_ACTOR_SKILL = 0x8e0,
    // Animation refresh compares the cached mode with the current ACTOR_MODE.
    DD_ABI_ACTOR_ANIM_STATE = 0xac8, DD_ABI_ACTOR_ANIM_MODE = 0xacc,
    DD_ABI_ACTOR_PALETTE = 0xb68, DD_ABI_ACTOR_ANIM = 0x10c0, DD_ABI_ACTOR_FX = 0x10c8,
    DD_ABI_ACTOR_MODE = 0x1248
};

// Byte offsets from the start of the actor's vtable.
enum { DD_ABI_VT_GET_ACTOR_CLASS = 0x30, DD_ABI_VT_REFRESH_ANIMATION = 0x40 };

// Actor pointers relative to the capture passed to PlayFriendlyAttackFx.
enum { DD_ABI_ACT_OUT_PERFORMER = 0x10, DD_ABI_ACT_OUT_TARGET = 0x18 };

// Hero's refresh switch copies CLASS_ACT_OUT_ANIM for this uint32_t state.
enum { DD_ABI_ANIM_STATE_ATTACK_FRIENDLY = 0x14 };

// SetCurrentModeId writes ACTOR_MODE. PlayAnimation and PlayTargetFx look
// up MODE_ID in the class mode vector. PlayAnimation tries "<animation>_<mode>"
// on the existing sprite. Automatic self-casts match the skill IDs against
// SKILL_HASH in the actor's skill list.
enum {
    DD_ABI_MODE_NAME = 0x00, DD_ABI_MODE_ID = 0x20,
    DD_ABI_MODE_BATTLE_COMPLETE_SKILL_ID = 0x4c, DD_ABI_MODE_AFFLICTION_SKILL_ID = 0x50,
    DD_ABI_MODE_SIZE = 0x90
};

// Battle retains the original ActorCombatSkill* past the zoom call.
enum { DD_ABI_BATTLE_SKILL = 0x238 };

// Native combat skill fields. Target fields are stored in main/head/chest order.
enum {
    DD_ABI_SKILL_ID = 0x08, DD_ABI_SKILL_HASH = 0x4c,
    DD_ABI_SKILL_ANIM = 0x9c, DD_ABI_SKILL_FX = 0xdc,
    DD_ABI_SKILL_TARGET = 0x11c, DD_ABI_SKILL_TARGET_HEAD = 0x15c,
    DD_ABI_SKILL_TARGET_CHEST = 0x19c,
    DD_ABI_SKILL_MISS = 0x1dc, DD_ABI_SKILL_MISS_HEAD = 0x21c,
    DD_ABI_SKILL_MISS_CHEST = 0x25c,
    // Two inline float[2] pairs in x, y order.
    DD_ABI_SKILL_AREA_POS_OFFSET = 0x370, DD_ABI_SKILL_TARGET_AREA_POS_OFFSET = 0x378,
    DD_ABI_SKILL_IS_MOVE = 0x3ac, DD_ABI_SKILL_IS_RIPOSTE = 0x3ad
};

// Spine resource returned by ResourceHandle::Get, then the constructed sprite.
enum { DD_ABI_SPINE_SKELETON_DATA = 0x10, DD_ABI_SPINE_ANIMATION_STATE_DATA = 0x18 };
enum {
    DD_ABI_SPRITE_PARTS = 0x20, DD_ABI_SPRITE_EVENTS = 0x50,
    DD_ABI_SPRITE_CLEAR_CALLBACKS = 0x90
};

// Hero step registration in InitSpineSprites. See targets.h for ownership
// and the calling convention of TryEmplace and EmplaceReallocate.
enum {
    DD_ABI_EVENT_MAP_HEAD = 0x08, DD_ABI_EVENT_NODE_NEXT = 0x00, DD_ABI_EVENT_NODE_KEY = 0x10,
    DD_ABI_EVENT_NODE_CALLBACKS = 0x18,
    DD_ABI_STEP_VPTR = 0x00, DD_ABI_STEP_ACTOR = 0x08,
    DD_ABI_FUNCTION_IMPL = 0x38, DD_ABI_FUNCTION_SIZE = 0x40
};

// The hero step callback's MSVC std::function vtable has six Win64 pointer
// slots. The scanner uses zero-based slot indices for copy and invoke.
enum { DD_ABI_STEP_VTABLE_COUNT = 6, DD_ABI_STEP_COPY_INDEX = 0, DD_ABI_STEP_INVOKE_INDEX = 2 };

// HeroUIAssets map as traversed by UpdateHeroPreview. The sentinel's parent
// is the root of the MSVC red-black tree. The key is the hero class hash.
enum {
    DD_ABI_UI_NODE_LEFT = 0x00, DD_ABI_UI_NODE_PARENT = 0x08, DD_ABI_UI_NODE_RIGHT = 0x10,
    DD_ABI_UI_NODE_IS_NIL = 0x19, DD_ABI_UI_NODE_KEY = 0x20, DD_ABI_UI_NODE_IDLE = 0x60
};
