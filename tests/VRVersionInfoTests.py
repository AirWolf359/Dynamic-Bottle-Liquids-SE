"""Checks the file details Windows reads from the built Skyrim VR DLL."""
import ctypes
import sys
from ctypes import wintypes

path, version = sys.argv[1:]
api = ctypes.WinDLL("version", use_last_error=True)
size = api.GetFileVersionInfoSizeW(path, None)
if not size:
    sys.exit(f"{path} has no version details (error {ctypes.get_last_error()})")
data = ctypes.create_string_buffer(size)
if not api.GetFileVersionInfoW(path, 0, size, data):
    sys.exit(f"cannot read version details (error {ctypes.get_last_error()})")


def query(key):
    value, length = ctypes.c_void_p(), wintypes.UINT()
    if not api.VerQueryValueW(data, key, ctypes.byref(value), ctypes.byref(length)):
        sys.exit(f"{key} is missing")
    return value.value, length.value


def text(name):
    return ctypes.wstring_at(query(f"\\StringFileInfo\\040904b0\\{name}")[0])


fixed = ctypes.cast(query("\\")[0], ctypes.POINTER(wintypes.DWORD))
for name, i in (("FILEVERSION", 2), ("PRODUCTVERSION", 4)):
    numbers = ".".join(str(n) for d in (fixed[i], fixed[i + 1]) for n in (d >> 16, d & 0xFFFF))
    if numbers != version:
        sys.exit(f"{name} is {numbers}, expected {version}")
for name in ("FileVersion", "ProductVersion"):
    if text(name) != version:
        sys.exit(f"{name} is {text(name)}, expected {version}")
for name in ("CompanyName", "FileDescription", "LegalCopyright", "ProductName", "OriginalFilename", "Comments"):
    if not text(name):
        sys.exit(f"{name} is empty")
    print(f"{name}: {text(name)}")
print(f"Version: {version}")
