#!/usr/bin/env python3
"""
Post-build script for NerdMiner_v2 firmware merging.
Uses PlatformIO's active upload manifest so every board keeps its configured
flash offsets, and generates factory and application-update images.

Usage: Add to platformio.ini environments:
extra_scripts =
    pre:auto_firmware_version.py
    post:post_build_merge.py
"""

import os
import subprocess
from pathlib import Path

Import("env")

def get_firmware_version():
    """Get firmware version from git"""
    try:
        result = subprocess.run(["git", "describe", "--tags", "--dirty"], 
                              stdout=subprocess.PIPE, text=True, 
                              cwd=env.subst("$PROJECT_DIR"))
        if result.returncode == 0:
            version = result.stdout.strip()
            # Clean up version string
            version = version.replace('Release', '').replace('release', '')
            return version
    except:
        pass
    return "dev"

def parse_flash_size(value):
    """Convert PlatformIO board flash-size values such as 4MB/16MB to bytes."""
    if isinstance(value, int):
        return value
    if not value:
        return 0

    text = str(value).strip().upper()
    multipliers = {
        "KB": 1024,
        "MB": 1024 * 1024,
        "K": 1024,
        "M": 1024 * 1024,
    }
    for suffix, multiplier in multipliers.items():
        if text.endswith(suffix):
            return int(float(text[:-len(suffix)])) * multiplier
    return int(text, 0)

def get_flash_capacity(env):
    """Read the active board's flash capacity instead of assuming 4MB."""
    candidates = [
        env.GetProjectOption("board_upload.flash_size", None),
        env.GetProjectOption("board_build.flash_size", None),
        env.BoardConfig().get("upload.flash_size"),
    ]
    for value in candidates:
        try:
            capacity = parse_flash_size(value)
            if capacity > 0:
                return capacity
        except (TypeError, ValueError):
            pass
    return 0x400000

def parse_flash_address(env, value):
    """Resolve a PlatformIO/SCons address value to an integer."""
    if isinstance(value, int):
        return value
    return int(env.subst(str(value)), 0)

def get_merge_images(env, firmware_file):
    """Return the exact image list and offsets PlatformIO would upload."""
    images = []
    for index, (address, image_path) in enumerate(env.get("FLASH_EXTRA_IMAGES", [])):
        path = Path(env.subst(str(image_path)))
        label = path.stem or f"extra_image_{index}"
        images.append((label, parse_flash_address(env, address), path))

    app_offset = parse_flash_address(
        env,
        env.get("ESP32_APP_OFFSET", env.BoardConfig().get("upload.offset_address", "0x10000")),
    )
    images.append(("firmware", app_offset, firmware_file))
    return images

def create_merged_firmware(source, target, env):
    """Main function called after firmware build"""
    
    # Get build info
    project_dir = Path(env.subst("$PROJECT_DIR"))
    build_dir = Path(env.subst("$BUILD_DIR"))
    env_name = env.subst("$PIOENV")
    version = get_firmware_version()
    
    print(f"\n🔨 Building firmware files for {env_name}...")
    
    # File paths in build directory
    firmware_file = build_dir / "firmware.bin"
    
    # Check if firmware exists
    if not firmware_file.exists():
        print(f"❌ Firmware file not found: {firmware_file}")
        return
    
    mcu = env.BoardConfig().get("build.mcu", "unknown")
    print(f"📱 Target MCU: {mcu}")
    
    # Output directory with version subfolder
    version_dir = project_dir / "firmware" / version
    version_dir.mkdir(parents=True, exist_ok=True)
    
    # Output filenames (simplified names)
    factory_file = version_dir / f"{env_name}_factory.bin"
    update_file = version_dir / f"{env_name}_firmware.bin"
    
    # 1. Create update file (just copy firmware.bin)
    try:
        import shutil
        shutil.copy2(firmware_file, update_file)
        print(f"✅ Firmware: {update_file.name}")
    except Exception as e:
        print(f"❌ Error creating firmware file: {e}")
        return
    
    # 2. Create factory file (merged)
    try:
        # Size the merge buffer from the selected board's flash manifest.
        merged_size = get_flash_capacity(env)
        print(f"   💾 flash capacity: {merged_size // (1024 * 1024)}MB")
        merged_data = bytearray([0xFF] * merged_size)
        max_address = 0
        
        # Merge the same images at the same offsets used by PlatformIO upload.
        for file_type, address, file_path in get_merge_images(env, firmware_file):
            if not file_path.exists():
                raise FileNotFoundError(f"required {file_type} image not found: {file_path}")

            with open(file_path, 'rb') as f:
                data = f.read()

            print(f"   📄 {file_type} at 0x{address:06X}: {len(data)} bytes")

            if address + len(data) > merged_size:
                raise ValueError(
                    f"{file_type} ends at 0x{address + len(data):X}, "
                    f"beyond {merged_size // (1024 * 1024)}MB flash capacity"
                )
            merged_data[address:address+len(data)] = data
            max_address = max(max_address, address + len(data))
        
        # Find actual end of data (round up to 4K boundary)
        actual_end = ((max_address + 4095) // 4096) * 4096
        
        # Write factory file
        with open(factory_file, 'wb') as f:
            f.write(merged_data[:actual_end])
        
        print(f"✅ Factory: {factory_file.name} ({actual_end} bytes)")
        
    except Exception as e:
        print(f"❌ Error creating factory file: {e}")
        raise

# Add post-build hook
env.AddPostAction("$BUILD_DIR/firmware.bin", create_merged_firmware)
