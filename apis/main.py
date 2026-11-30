import asyncio
from contextlib import asynccontextmanager

from fastapi import FastAPI

import taildrop
import tailscale
import xmpp


@asynccontextmanager
async def lifespan(app: FastAPI):
    taildropRouter = taildrop.TaildropRouter().bind(port=4444)
    try:
        async with xmpp.lifespan(app) as xmpp_state:
            yield xmpp_state
    finally:
        await asyncio.to_thread(taildropRouter.close)


app = FastAPI(lifespan=lifespan)
app.include_router(tailscale.router)
app.include_router(xmpp.router)
