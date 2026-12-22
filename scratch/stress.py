"""重复运行工作台测试，统计各并行方式的失败次数和耗时。"""
import collections, re, subprocess, sys
mode, runs, jobs = sys.argv[1], int(sys.argv[2]), sys.argv[3]
fails = collections.Counter()
for i in range(runs):
    out = subprocess.run(["ctest", "--test-dir", "build/desktop", "--parallel", jobs, "--output-on-failure"],
                         capture_output=True, text=True, errors="replace").stdout
    total = re.search(r"Total Test time \(real\) = +([\d.]+)", out)
    bad = re.findall(r"#\d+: (\S+) \.*\*\*\*(\w+)", out)
    fails.update(n for n, _ in bad)
    print(f"STRESS {mode} run {i+1}: {total and total[1]}s failed={[n for n, _ in bad]}", flush=True)
    for m in re.finditer(r"\*\*\*\w+ .*\n(?:.*\n){0,3}", out): print("   ", m[0].replace("\n", " | ")[:300], flush=True)
print(f"STRESS {mode} total: {dict(fails)} in {runs} runs", flush=True)
