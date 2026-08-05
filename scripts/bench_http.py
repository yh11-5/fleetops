import threading, time, http.client, statistics, sys

N = int(sys.argv[1]) if len(sys.argv) > 1 else 1000
HOST, PORT, PATH = "localhost", 8080, "/api/status"

results, errors = [], []
lock = threading.Lock()

def worker(_):
    t0 = time.perf_counter()
    try:
        conn = http.client.HTTPConnection(HOST, PORT, timeout=15)
        conn.request("GET", PATH)
        resp = conn.getresponse()
        body = resp.read()
        dt = (time.perf_counter() - t0) * 1000
        with lock:
            results.append((dt, resp.status, len(body)))
        conn.close()
    except Exception as e:
        with lock:
            errors.append(str(e))

t = time.perf_counter()
threads = [threading.Thread(target=worker, args=(i,)) for i in range(N)]
for th in threads: th.start()
for th in threads: th.join()
elapsed_ms = (time.perf_counter() - t) * 1000

results.sort()
lat = [r[0] for r in results]
ok = [r for r in results if r[1] == 200]
if lat:
    p50 = lat[int(len(lat)*0.50)]
    p99 = lat[int(len(lat)*0.99)]
    print(f"[HTTP {N} 并发 GET {PATH}]")
    print(f"总耗时={elapsed_ms:.0f}ms  成功200={len(ok)}/{N}  错误={len(errors)}")
    print(f"延迟  min={lat[0]:.2f}ms  P50={p50:.2f}ms  P99={p99:.2f}ms  max={lat[-1]:.2f}ms")
else:
    print(f"[HTTP {N} 并发] 全部失败 errors={len(errors)}, 前3: {errors[:3]}")
