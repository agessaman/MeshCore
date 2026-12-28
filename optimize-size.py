# The Arduino nRF52 platform compiles everything, itself included, with -Ofast.
# Swap that for -Os on builds that would not fit otherwise.
Import("env")

run = env["SPAWN"]


def spawn(sh, escape, cmd, args, spawn_env):
    return run(sh, escape, cmd, ["-Os" if a == "-Ofast" else a for a in args], spawn_env)


env["SPAWN"] = spawn
