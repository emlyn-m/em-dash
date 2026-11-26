import asyncio
import logging
from contextlib import asynccontextmanager

from fastapi import FastAPI

import taildrop
import tailscale
import xmpp

log = logging.getLogger("uvicorn.error")


@asynccontextmanager
async def lifespan(app: FastAPI):
    taildropRouter = None
    try:
        taildropRouter = taildrop.TaildropRouter().bind(port=4444)
    except Exception:
        log.exception("taildrop unavailable")

    try:
        async with xmpp.lifespan(app) as xmpp_state:
            yield xmpp_state
    finally:
        if taildropRouter:
            await asyncio.to_thread(taildropRouter.close)


app = FastAPI(lifespan=lifespan)
app.include_router(tailscale.router)
app.include_router(xmpp.router)
