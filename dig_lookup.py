Import("env")

def lookup(hostname):
    import subprocess

    if not hostname.endswith(".local"):
        return hostname

    result = subprocess.run(
        ["dig", "+short", "-p", "5353", "@224.0.0.251", hostname],
        timeout=3,
        encoding="utf-8",
        capture_output=True,
        check=True)

    return result.stdout.strip()

if env.GetProjectOption("upload_port"):
    env.Replace(UPLOAD_PORT=lookup(env.GetProjectOption("upload_port")))
