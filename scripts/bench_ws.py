import asyncio, websockets, time, sys

N = int(sys.argv[1]) if len(sys.argv) > 1 else 2000
DURATION = 10
URI = "ws://localhost:8080/ws"

async def holder(i):
    try:
        async with websockets.connect(URI, open_timeout=15, ping_interval=None, max_size=2**20) as ws:
            count = 0
            end = time.monotonic() + DURATION
            while time.monotonic() < end:
                try:
                    await asyncio.wait_for(ws.recv(), timeout=2.0)
                    count += 1
                except asyncio.TimeoutError:
                    break
            return ("ok", count)
    except Exception as e:
        return ("err", f"{type(e).__name__}:{str(e)[:90]}")

async def main():
    t0 = time.monotonic()
    tasks = [asyncio.create_task(holder(i)) for i in range(N)]
    results = await asyncio.gather(*tasks, return_exceptions=True)
    elapsed = time.monotonic() - t0
    oks = [r for r in results if isinstance(r, tuple) and r[0] == "ok"]
    errs = [r for r in results if isinstance(r, tuple) and r[0] == "err"]
    total_msgs = sum(r[1] for r in oks)
    avg = total_msgs / len(oks) if oks else 0
    print(f"[WS {N} 并发] 总耗时={elapsed:.1f}s  窗口={DURATION}s")
    print(f"成功保持活跃={len(oks)}/{N}  握手失败={len(errs)}")
    print(f"接收消息 总计={total_msgs}  平均每连接={avg:.1f}条 (~{avg/DURATION:.1f}/s)")
    if errs:
        print("失败示例:", errs[:5])

asyncio.run(main())
