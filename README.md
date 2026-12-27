<img src="https://ironfang.pages.dev/favicon.svg" width="96" alt="Ironfang's icon: a steel fang">

# Ironfang

A UCI chess engine in C++: bitboards, an alpha-beta search and an NNUE evaluation.
It plays in any UCI-compatible GUI (Cute Chess, Arena, BanksiaGUI, En Croissant, ...).

- **Download**: [Releases](https://github.com/cmd-anurag/Ironfang/releases). The release notes say which file fits which device.
  - **Linux and Windows 10/11**, six builds each: x86-64-vnni512 and x86-64-avx512 (AVX-512 CPUs with and
    without VNNI), x86-64-avxvnni (AVX-VNNI, such as Intel Core of the 12th generation or newer), x86-64-bmi2 (Intel
    Haswell / AMD Zen 3 or newer), x86-64-avx2 (AMD Zen 1 / Zen 2 and Excavator, whose `pext` is slow) and
    x86-64-sse41-popcnt (older CPUs without AVX2).
  - **Linux on 64-bit ARM**: armv8, and armv8-dotprod for CPUs with the dot product instructions.
  - **Android 10 or later**, for apps that accept UCI engines: android-armv8-dotprod, and android-armv8 for
    older phones.
- **Play it in your browser**: <https://ironfang.pages.dev>

## Development

Hand-written up to 1.0; since then AI-assisted coding under the author's design and architecture decisions, rules, and SPRT-gated choices. Own net, trained from scratch.

The source code is closed since 1.0 (the 1.0 source was published under the MIT License in 2025).

## Licence

Free to use and to redistribute unmodified, including in tournaments and rating lists: see [LICENSE](LICENSE).
Third-party notices: [NOTICE](NOTICE).
