#!/usr/bin/env python3
"""Generates the Vulkan backend's extensions (lib/gpu/backends/vulkan/src/vulkan_extensions.h) from the names below and
the Vulkan registry: the enumeration, each extension's name and whether the instance or a device has it, what each needs
enabled with it, and the lookup of an extension by its name."""

import os
import re
import xml.etree.ElementTree as ElementTree

from tools.gen import perfect_hash
from tools.gen.gen_common import ROOT, banner, namespaced, write

SOURCE = os.path.join(ROOT, "lib", "gpu", "backends", "vulkan", "src")
REGISTRY = os.path.join(ROOT, "third_party", "vulkan-registry", "vk.xml")

# The version of Vulkan that the backend requires, which has every extension that it promoted.
VERSION = (1, 3)

# The extensions that the backend uses, by their names without the VK_ prefix. An extension that one of them depends on
# is listed too.
EXTENSIONS = (
    "EXT_debug_utils",
    "EXT_metal_surface",
    "EXT_mutable_descriptor_type",
    "EXT_swapchain_colorspace",
    "KHR_acceleration_structure",
    "KHR_android_surface",
    "KHR_deferred_host_operations",
    "KHR_dynamic_rendering_local_read",
    "KHR_external_memory_win32",
    "KHR_push_descriptor",
    "KHR_ray_query",
    "KHR_surface",
    "KHR_swapchain",
    "KHR_video_decode_av1",
    "KHR_video_decode_h264",
    "KHR_video_decode_h265",
    "KHR_video_decode_queue",
    "KHR_video_queue",
    "KHR_wayland_surface",
    "KHR_win32_surface",
    "KHR_xcb_surface",
)


def needed_by(depends, promoted):
    """Returns the extensions that an expression of the registry's `depends` needs beyond VERSION, by their names. In
    the expression, + is and, and a comma is or, of equal precedence from the left. Of alternatives, it takes the one
    that needs the fewest."""
    tokens = re.findall(r"\w+|[+,()]", depends)

    def term():
        token = tokens.pop(0)
        if token == "(":
            value = expression()
            tokens.pop(0)
            return value
        core = re.fullmatch(r"VK_VERSION_(\d+)_(\d+)", token) or re.fullmatch(r"VK_VERSION_(\d+)_(\d+)",
                                                                              promoted.get(token, ""))
        if core and (int(core.group(1)), int(core.group(2))) <= VERSION:
            return frozenset()
        return frozenset((token,))

    def expression():
        value = term()
        while tokens and tokens[0] != ")":
            operator = tokens.pop(0)
            other = term()
            value = value | other if operator == "+" else min(value, other, key=len)
        return value

    return expression()


def main():
    registry = ElementTree.parse(REGISTRY).getroot()
    found = {e.get("name"): e for e in registry.iter("extension")}
    promoted = {name: e.get("promotedto") or "" for name, e in found.items()}
    names = ["VK_" + name for name in EXTENSIONS]
    direct = {}
    for name in names:
        if name not in found:
            raise SystemExit("gen_vulkan: the registry has no %s" % name)
        depends = found[name].get("depends")
        direct[name] = needed_by(depends, promoted) if depends else frozenset()
        missing = sorted(direct[name] - set(names))
        if missing:
            raise SystemExit("gen_vulkan: %s depends on %s, which EXTENSIONS lacks" % (name, ", ".join(missing)))

    def closure(name):
        return frozenset((name,)).union(*(closure(other) for other in direct[name]))

    rows = []
    for name in names:
        mask = sum(1 << names.index(other) for other in closure(name))
        level = {"instance": "Instance", "device": "Device"}[found[name].get("type")]
        rows.append('    {"%s", VulkanExtensionLevel_%s, 0x%x},\n' % (name, level, mask))
    write(os.path.join(SOURCE, "vulkan_extensions.h"), namespaced([
        banner(__file__, "the Vulkan registry"),
        "\n// The extensions that the Vulkan backend uses, of the instance and of a device.\n",
        '\n#pragma once\n\n#include "pr/base.h"\n#include "pr/string_view.h"\n'], [
        "\n// An extension that the backend uses.\nenum {\n",
        *("    VulkanExtension_%s,\n" % name for name in EXTENSIONS),
        "    VulkanExtension_Count,\n};\ntypedef uint32_t VulkanExtension;\n",
        "\n// A set of extensions: bit k is extension k.\ntypedef uint32_t VulkanExtensionFlags;\n",
        "static_assert(VulkanExtension_Count <= 32);\n",
        "\n// Who has an extension: the instance, or a device of it.\nenum {\n",
        "    VulkanExtensionLevel_Instance,\n    VulkanExtensionLevel_Device,\n};\n",
        "typedef uint8_t VulkanExtensionLevel;\n",
        "\n// An extension's name, who has it, and the extensions that are enabled with it: itself, and all that it depends",
        " on beyond Vulkan %d.%d, directly or through others.\n" % VERSION,
        "struct VulkanExtensionInfo {\n    const char* name;\n    VulkanExtensionLevel level;\n",
        "    VulkanExtensionFlags needed;\n};\n",
        "constexpr VulkanExtensionInfo kVulkanExtensions[VulkanExtension_Count] = {\n", *rows, "};\n",
        "\n// Returns the extension of a name, or VulkanExtension_Count if the backend does not use it.\n",
        "VulkanExtension vulkanExtensionNamed(PrStringView name);\n",
    ]))
    lookup = perfect_hash.PerfectHash("kVulkanExtensionName", names, lower=False)
    write(os.path.join(SOURCE, "vulkan_extensions.cpp"), namespaced([
        banner(__file__, "the Vulkan registry"),
        '\n#include "gpu/backends/vulkan/src/vulkan_extensions.h"\n',
        '\n#include "pr/perfect_hash.h"\n'], [
        "namespace {\n", lookup.tables(), "\n} // namespace\n",
        "\nVulkanExtension vulkanExtensionNamed(PrStringView name) {\n", lookup.lookup("name", "index"),
        "    return %s ? index : VulkanExtension_Count;\n}\n" % lookup.confirm("name", lookup.name("index")),
    ]))


if __name__ == "__main__":
    main()
