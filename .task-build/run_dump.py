import subprocess, os
env=dict(os.environ); env["PRT_DUMP"]="1"
r=subprocess.run([".task-build/dev_clean"],capture_output=True,text=True,env=env)
open(".task-build/dump.txt","w").write(r.stderr)
print(r.stdout)
