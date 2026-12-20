# SPDX-License-Identifier: GPL-3.0-or-later
# PlatformIO pre-script (Windows only): shorten long include paths.
#
# On Windows, GCC 8.4.0 (xtensa-esp32s3-elf-g++) expands SCons's @tmpfile
# response file and spawns cc1plus.exe via CreateProcess(), whose hard command
# line limit is 32,767 characters. With ~40 libraries and ~380+ ESP32-S3 SDK
# include directories, the expanded command exceeds that limit and fails with
# "CreateProcess: No such file or directory".
#
# Instead of mutating env["CPPPATH"] (which breaks AppendUnique string checks
# and races LibraryBuilder mutations for libraries like CayenneLPP that use
# libLDFMode=chain+), this script creates short directory junctions under .pio/
# and overrides $_CPPINCFLAGS at command-expansion time. Every env.Clone()
# inherits the hook, CScanner sees the original CPPPATH untouched, include order
# is preserved (so arch/esp32/fatfs_exfat stays ahead of framework headers), and
# duplicate include dirs are dropped. No-op on non-Windows hosts.
import os
import subprocess

Import("env")  # noqa: F821 - provided by PlatformIO/SCons

if os.name == "nt":
    _project_dir = os.path.normpath(env.subst("$PROJECT_DIR"))  # noqa: F821
    _proj_norm = os.path.normcase(_project_dir)
    _proj_prefix = _proj_norm + os.sep
    _pio_dir = os.path.join(_project_dir, ".pio")
    os.makedirs(_pio_dir, exist_ok=True)

    # Clean up obsolete .pio/_fw junction from earlier revision.
    _old_fw_link = os.path.join(_pio_dir, "_fw")
    if os.path.lexists(_old_fw_link):
        try:
            os.rmdir(_old_fw_link)
        except OSError:
            pass

    def _ensure_junction(link_path, target_dir):
        need_link = True
        if os.path.lexists(link_path):
            try:
                if os.path.normcase(os.path.realpath(link_path)) == os.path.normcase(os.path.realpath(target_dir)):
                    need_link = False
                else:
                    os.rmdir(link_path)
            except OSError:
                need_link = True
        if need_link:
            subprocess.check_call(
                ["cmd", "/c", "mklink", "/J", link_path, target_dir],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )

    _platform = env.PioPlatform()  # noqa: F821
    _fw_dir = _platform.get_package_dir("framework-arduinoespressif32") if _platform else None
    _mcu = env.BoardConfig().get("build.mcu", "esp32s3")  # noqa: F821
    _libdeps_dir = os.path.join(env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PIOENV"))  # noqa: F821

    # Order matters: most-specific prefix first so sdk_inc wins over fw.
    _candidates = []
    if _fw_dir and os.path.isdir(_fw_dir):
        _sdk_inc = os.path.join(_fw_dir, "tools", "sdk", _mcu, "include")
        if os.path.isdir(_sdk_inc):
            _candidates.append(("i", _sdk_inc))
        _candidates.append(("f", _fw_dir))
    if _libdeps_dir and os.path.isdir(_libdeps_dir):
        _candidates.append(("l", _libdeps_dir))

    _mappings = []
    _summary = []
    for _name, _target in _candidates:
        _link = os.path.join(_pio_dir, _name)
        _ensure_junction(_link, _target)
        _exact_target = os.path.normpath(_target)
        _norm_target = os.path.normcase(_exact_target)
        _abs_link = os.path.normpath(_link)
        _mappings.append((_norm_target, _norm_target + os.sep, _exact_target, _abs_link))
        _summary.append(".pio/%s" % _name)

    if _mappings:
        def _flatten(seq):
            if seq is None:
                return
            if isinstance(seq, (list, tuple)):
                for item in seq:
                    for sub in _flatten(item):
                        yield sub
            else:
                yield seq

        def _rewrite_path(abs_p):
            norm = os.path.normcase(os.path.normpath(abs_p))
            for norm_target, norm_target_prefix, exact_target, abs_link in _mappings:
                if norm == norm_target:
                    return abs_link
                if norm.startswith(norm_target_prefix):
                    rel = os.path.relpath(os.path.normpath(abs_p), exact_target)
                    return os.path.join(abs_link, rel)
            return None

        def _short_incflags(target, source, env, for_signature):
            incprefix = env.subst("$INCPREFIX") or "-I"
            incsuffix = env.subst("$INCSUFFIX") or ""
            result = []
            seen_keys = set()
            for p in _flatten(env.get("CPPPATH", [])):
                raw = p.get_abspath() if hasattr(p, "get_abspath") else env.subst(str(p))
                if not raw:
                    continue
                abs_p = os.path.normpath(raw if os.path.isabs(raw) else os.path.join(_project_dir, raw))
                rewritten = _rewrite_path(abs_p)
                target_abs = rewritten if rewritten is not None else abs_p
                norm_key = os.path.normcase(os.path.normpath(target_abs))
                if norm_key in seen_keys:
                    continue
                seen_keys.add(norm_key)
                if norm_key == _proj_norm:
                    out = "."
                elif norm_key.startswith(_proj_prefix):
                    out = os.path.relpath(target_abs, _project_dir).replace("\\", "/")
                else:
                    out = target_abs.replace("\\", "/")
                result.append(incprefix + out + incsuffix)
            return result

        env["_WIN_SHORT_INCFLAGS"] = _short_incflags  # noqa: F821
        env["_CPPINCFLAGS"] = "$( ${_WIN_SHORT_INCFLAGS} $)"  # noqa: F821
        print("[win_short_cpppath] junctions: %s" % ", ".join(_summary))
