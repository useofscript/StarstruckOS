StarstruckOS live disc
======================

This disc (or USB stick) starts StarstruckOS straight from the disc.
Nothing is installed on your PC.

How to start it:
  1. Put the disc in, or plug in the USB stick.
  2. Turn the PC on and open its boot menu (often F12, F11, F10, F8 or Esc;
     it depends on the PC maker).
  3. Pick the entry that says UEFI and the disc or USB stick.

You need a PC that starts in UEFI mode. Old "Legacy BIOS" PCs are not
supported.

Secure Boot: a signed StarstruckOS disc has the file
EFI/STARSTRUCK/keys/StarstruckOS-SecureBoot.cer. To start it with Secure
Boot on, add that file once to your PC's allowed keys in its firmware setup
(the Secure Boot page, an option like "Enroll key from file" or "Append
db"). Don't pick anything that deletes or resets keys. Windows keeps
working. Without that step, turn Secure Boot off to start the disc; it then
shows UNVERIFIED if its files can't be checked.

StarstruckOS is early, test-only software. It has only been tested in the
QEMU virtual machine so far, not on real PCs.
