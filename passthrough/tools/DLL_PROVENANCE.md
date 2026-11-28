# Binary provenance

## `src/vendor/openvr/bin/openvr_api.dll`

- SHA256: `E61701F75930B4C47615D17F5901CA62EDF1A948F5EA804D4CBBDC94AD2E6E2E`
- Copied from `D:\Program Files\Steam\openvr_api.dll` (SteamVR installation,
  file date 2025-08-15) on 2026-11-28.
- This is the exact DLL used while developing and verifying the passthrough
  overlay. It is Valve's OpenVR API runtime and is loaded by
  `steamvr_overlay.exe`; the matching import library (`openvr_api.lib`) and
  header (`openvr.h`) are vendored alongside it.
- The release workflow copies this DLL into the zip without modification.
  Verify the hash above before trusting a built release.

## Rift S driver DLL (not shipped)

The tracking driver must be the **stock** version installed by Meta Horizon.
Two known hashes on this machine:

- stock (good): `34404979F32AC310922C8AC725DE2B4A4C83D24ABFD667917702B16B45A4A4C2`
- patched (breaks controller tracking): `DABB1A3B91E16D51E9C017AD3FC6112F8BAADAB4E5E795E074BD74A3B5C91525`

`verify_dll.ps1` checks this before starting and aborts on the patched version.
The DLL itself is not bundled.
