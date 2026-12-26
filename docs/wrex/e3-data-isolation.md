# E3 Windows developer candidate — data and application isolation

This candidate builds on E2 (26f49ab) and has not been validated against stock
OrcaSlicer on a real Windows desktop. E2's user-reported offline three-color coin
preview, prime tower and restart persistence look good; Resource Monitor showed
no obvious slicer activity. This was a screening test, not a complete egress
audit; cloud opt-in/revocation and opaque vendor/browser traffic remain open.
The saved reference project is Wrex Coin 3.3mf. Older projects with embedded
conflicting filament profiles are retained for future protected import tests.
No printer firmware change, dispatcher or live website change is required.

## Selected root

- GUI default is the independent WREX-S application data root, or an existing
  sibling wrex_data_dir in the portable package. Explicit CLI --datadir is
  checked before any data-root creation. The selected directory is marked
  .wrex-s-data-v1. Known dedicated E2 roots retain their local configuration.
- Refuse stock directory names, upstream data_dir, stock config in unmarked
  arbitrary directories, root aliases (including Windows reparse points),
  nested symlinks/junctions and broad nonempty directories. A clean CLI
  staging directory containing only system/user profile directories is valid.
  A relocated/copy-only stock tree cannot always be identified by name.
  This is an accidental-overlap guard, not a security sandbox or protection
  against hostile concurrent path changes, hardlinks or OS policy changes.
- The inherited config file name remains compatible inside WREX's root;
  the marker does not grant trust to a file or enable cloud. Export presets
  explicitly from Orca and import them into WREX. Do not copy credentials,
  caches, registry records or the full upstream data tree.
- Temporary files use a separate wrex-s temp directory, and instance hash/IPC
  identity includes WREX-S and the selected root. Existing source baseline,
  new candidate and stock program can remain installed separately. Use a
  fresh portable root for testing; previous E2 data need not be moved.
- Windows WebView2 is directed to the selected root's cache/wrex-webview2.
  Actual runtime location, registry policy overrides, WebView2 traffic and
  separation of individual provider web sessions remain to be verified.
- Orca refresh token keychain service is WREX-S/Orca/v1/<SHA256 of root>;
  encrypted fallback and lock are WREX-specific v1 files within that root.
  Key derivation includes this namespace. Old global E2 and stock secrets
  are neither migrated nor removed. Explicit authentication is needed again
  for any previously opted-in Orca account. No real account was tested.
- Windows file and URL association mutation is disabled in this developer
  candidate; the preferences explain that existing settings are untouched.
  E2 inherited an unconditional registration of orcaslicer:// and may have
  altered it on computers which ran that build. E3 does not automatically
  repair an association or choose a default application on the user's behalf.
  Dedicated shell integration, installer/MSIX, macOS and Linux desktop
  registration audits are still pending before broader distribution.

## Validation

C++17 smoke checks exercised the same root guard on Linux with synthetic
directories, a stock sentinel, symlink, nested link and CLI staging root.
Added Catch2 checks for root selection and encrypted credential isolation
(two roots, copied secret rejection and logout isolation). The Windows
workflow additionally tests the packaged CLI with a fake stock tree and
junction after the offline slice. No sensitive items or real account are used.
Windows compilation and real runtime tests are required before acceptance.

E3 first candidate deliberately does not claim full provider or account
isolation: upstream Bambu DLL internals and sign-in/profile synchronization
remain to be verified, and separate provider web storage/profile namespaces
must be designed before simultaneous provider use. Do not sign in or enable
vendor networking until that validation is ready. C6.3+ protected 3MF import
behavior remains a subsequent task (saved projects can still select their
embedded presets). Existing WREX/WREX-C and the E2 branch remain unchanged.
