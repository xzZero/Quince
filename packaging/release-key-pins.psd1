# Key blocks verify-release.ps1 lets a release package hold.
# Published PRIVATE keys (not secret: their projects publish them, so anyone can sign with them)
# that upstream binaries embed on purpose (owner decision 2026-12-09, L-811), pinned
# by the SHA-256 of the whole BEGIN ... END block with whitespace removed.
# A data file, not parameters, so no run can add a pin without changing the repository (A2-7 L1).
# Each pin is bound to the one file that carries it, by its path in the package (the zip's
# WSMac-<version>-win64 folder, or the installer's app folder); in any other file it fails (A2-7 L2).
@{
    # reims-vgpu 3731afd crates/reims-restore/keys/project-root.key, project-intermediate.key and
    # project-leaf.key, the LocalPolicy keys anchors.rs builds into every VM (published by design).
    'cache\cargo\bin\reims-ctl.exe' = @(
        '82c6a4ba76b41dd95bdae7276880ef75fc229d6d27df2e79276a0f1263400afe',
        '6e776caca06a07c2b32ef4071652e0991acf138eb57b14415dc8b549ae6a535e',
        '17414d02effa5cc730b752a57cfe74efbc6fea332d8a5814eedfe40b8e4f2d2d'
    )
    # The gnutls 3.8.14 lib/crypto-selftests-pk.c test keys.
    'runtime\reims-ctl\qemu\current\bin\libgnutls-30.dll' = @(
        'c3459defde59823bfe13d6edb7f2d776775dc0489de98ca9c4322f948e278730',
        '05d6b9b8355fb9d7e8d6f4f49fa5aab89b23b63e9442f15da8be7894fac07f4b',
        'ea71262809fc57fca49da9608b04e834c1fefb1741262d382aa996b43da86853',
        '795e587670696549d1291e624987ae3a8aa224cd8182b853c3469e751f59afa0',
        'ab992f3966bc6b664d19b9638b88af9b213d4f4be61cd6657de49eff32108c24',
        '66aefba13ce815a6ff26663773b4fdce1faff87be51daa28930b31a63645de8c',
        '7d1af1e9fa2e1dc983e22c66894ef86c21e3e2ce4f8f7660401da96ef3596fcf',
        '003cc63927b31514f9365c3d8d8b279d2fa287617eccdf5eb7f499521c95cc67'
    )
}
