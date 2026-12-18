# Test your library with Caliza

1. Unzip Caliza on your computer. Back up saves, install **Caliza.pkg** on PS4 and open **Diagnostics**. The test build replaces your existing Caliza. For normal play you can stop here.
2. On the same trusted private network, open the address shown on the TV in your computer's browser. Choose **Diagnostics → Test my library → Copy instructions**. Paste into a coding assistant that can run commands in the unzipped folder. It needs Python 3.10 or later. No FTP or extra PS4 app is needed.
3. On the TV press **X** on **Connect computer**. Select **Allow** only if the six digits match. You have 90 seconds. Subsequent runs reuse this permission. To revoke it, choose **Diagnostics → Computer access → Disconnect**.

Prefer a terminal? Run one command in the extracted folder, replacing the example address with yours. On Windows use `py -3` instead of `python3`.

```sh
python3 caliza.pyz test http://192.168.1.25:8844 --all
```

Caliza runs each visible, launchable game for a minute and stops if it cannot return safely. Use `--game SLPM-65324` instead of `--all` for one disc. Finish scanning first. A moving counter can mean an animated menu. Check gameplay, sound and graphics separately. A frozen console may need manual recovery.

## Share a result

Open **review.md** in the printed folder under **Caliza-tests** in your home directory. Incomplete tests may return a nonzero exit code. Keep the folder private. To preview one disc's result, replace the path, serial and existing GitHub issue number below.

```sh
python3 caliza.pyz report "/path/to/batch" --serial SLPM-65324 --issue 20
```

Check the proposed text and destination. Paste the result yourself or repeat with `--approve CODE` and the printed approval code to post through an authenticated GitHub CLI. Check the thread before retrying a timed-out submission. The summary includes the disc ID, build, renderer and measurements. It omits filenames, IPs, logs, screenshots and keys.

## More control

Run `python3 caliza.pyz --help` or add `--help` after a command. Use the same address for every step. Replace RUN with the identifier returned by launch. Only a game started through these controls accepts input.

```sh
python3 caliza.pyz list 192.168.1.25
python3 caliza.pyz launch 192.168.1.25 --game SLPM-65324
python3 caliza.pyz pad 192.168.1.25 --run-id RUN --buttons start
python3 caliza.pyz frame 192.168.1.25 --run-id RUN
python3 caliza.pyz logs 192.168.1.25 --once --fps
python3 caliza.pyz return 192.168.1.25 --run-id RUN
```

Tests use separate cards and states. Settings, BIOS, NVRAM, account services and statistics can still be shared. Existing pairings remain active. The panel uses unencrypted HTTP. Anyone with the key and network access can control games and read logs. Use a trusted network and never forward these ports. Give your assistant access only to the files it needs. Review its privacy settings before letting it read local evidence.
