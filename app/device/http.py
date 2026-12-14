import asyncio
import base64
import json
import logging
import re

import httpx
from fastapi import APIRouter, Header, HTTPException, Request
from fastapi.responses import Response, StreamingResponse
from pydantic import BaseModel, Field

from app.device.security import verify_device_token
from app.device.protocol import PROTOCOL_VERSION, SAMPLE_RATE_HZ
from app.services.provider_budget import log_budget_summary, provider_budget_scope
from app.services.streaming_turn_service import stream_turn
from app.services.voice_trace import VoiceTrace

logger = logging.getLogger(__name__)
router = APIRouter(prefix="/api/device", tags=["device"])
TEXT_AUDIO_PCM_CHUNK_BYTES = 3_072  # Multiple of 3, so each base64 chunk is self-contained.


class DeviceTextAudioRequest(BaseModel):
    text: str = Field(min_length=1, max_length=500)
    session_id: str | None = Field(default=None, max_length=128)


def _authorize_text_audio(
    request: Request, device_id: str, authorization: str | None
) -> str:
    settings = request.app.state.settings
    if settings.device_auth_required:
        _authorize(request, device_id, authorization)
    client_host = request.client.host if request.client else "unknown"
    # In open demo mode, device IDs are intentionally arbitrary and public.
    # Key the quota only by client address so rotating IDs cannot bypass it.
    return client_host


def _authorize(request: Request, device_id: str, authorization: str | None) -> None:
    scheme, separator, token = (authorization or "").partition(" ")
    if (
        not separator
        or scheme.lower() != "bearer"
        or not verify_device_token(request.app.state.settings, device_id, token)
    ):
        raise HTTPException(status_code=401, detail="Device authentication failed")


@router.get("/{device_id}/status")
async def device_status(
    device_id: str, request: Request, authorization: str | None = Header(default=None)
) -> dict[str, object]:
    _authorize(request, device_id, authorization)
    records = await request.app.state.device_registry.snapshot(device_id)
    if not records:
        return {"device_id": device_id, "connected": False, "state": "UNKNOWN"}
    return records[0]


@router.get("/{device_id}/config")
async def device_config(
    device_id: str, request: Request, authorization: str | None = Header(default=None)
) -> dict[str, object]:
    _authorize(request, device_id, authorization)
    settings = request.app.state.settings
    return {
        "protocol_version": PROTOCOL_VERSION,
        "audio": {
            "sample_rate_hz": SAMPLE_RATE_HZ,
            "channels": 1,
            "bits_per_sample": 16,
            "codec": "pcm_s16le",
            "frame_duration_ms": 40,
        },
        "max_recording_seconds": settings.device_max_recording_seconds,
        "camera_enabled": settings.camera_enabled,
    }


@router.post("/{device_id}/camera/capture", response_class=Response)
async def capture_camera(
    device_id: str,
    request: Request,
    authorization: str | None = Header(default=None),
) -> Response:
    """Proxy one JPEG from the configured camera; callers cannot supply a URL."""
    _authorize(request, device_id, authorization)
    settings = request.app.state.settings
    if not settings.camera_transport_ready:
        raise HTTPException(status_code=503, detail="Camera capture is not configured with an approved transport")

    try:
        async with httpx.AsyncClient(timeout=httpx.Timeout(5.0, connect=2.0)) as client:
            async with client.stream(
                "GET",
                settings.camera_base_url.rstrip("/") + "/snapshot",
                headers={"Authorization": f"Bearer {settings.camera_token}"},
            ) as upstream:
                upstream.raise_for_status()
                if upstream.headers.get("content-type", "").split(";")[0].lower() != "image/jpeg":
                    raise HTTPException(status_code=502, detail="Camera did not return a JPEG")
                content_length = int(upstream.headers.get("content-length", "0") or "0")
                if content_length > settings.device_max_image_bytes:
                    raise HTTPException(status_code=413, detail="Camera image exceeds the configured limit")
                image = bytearray()
                async for block in upstream.aiter_bytes(16 * 1024):
                    image.extend(block)
                    if len(image) > settings.device_max_image_bytes:
                        raise HTTPException(status_code=413, detail="Camera image exceeds the configured limit")
    except HTTPException:
        raise
    except (httpx.HTTPError, ValueError) as error:
        logger.warning("Configured camera capture failed: %s", type(error).__name__)
        raise HTTPException(status_code=502, detail="Camera is unreachable") from error

    if not image.startswith(b"\xff\xd8\xff"):
        raise HTTPException(status_code=502, detail="Camera response is not a valid JPEG")
    await request.app.state.device_registry.camera_snapshot(device_id, len(image))
    return Response(
        content=bytes(image),
        media_type="image/jpeg",
        headers={"Cache-Control": "no-store", "X-Bella-Device": device_id},
    )


@router.post("/{device_id}/text-audio")
async def device_text_audio(
    device_id: str,
    body: DeviceTextAudioRequest,
    request: Request,
    authorization: str | None = Header(default=None),
) -> StreamingResponse:
    """Stream one text-only GPT Audio Mini turn as NDJSON text and PCM chunks."""
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", device_id):
        raise HTTPException(status_code=422, detail="Invalid device ID")
    settings = request.app.state.settings
    if settings.voice_test_enabled:
        raise HTTPException(
            status_code=403,
            detail="Device audio is disabled during bounded browser voice acceptance",
        )
    if not settings.openrouter_api_key:
        raise HTTPException(status_code=503, detail="GPT Audio Mini is not configured")

    principal = _authorize_text_audio(request, device_id, authorization)
    if not await request.app.state.rate_limiter.allow(
        f"device-text-audio:{principal}", settings.voice_requests_per_minute
    ):
        raise HTTPException(
            status_code=429,
            detail="Device voice request limit reached; try again shortly",
            headers={"Retry-After": "60"},
        )
    if not await request.app.state.voice_turn_gate.acquire():
        raise HTTPException(status_code=503, detail="Bella is busy; try again shortly")

    trace = VoiceTrace()
    queue: asyncio.Queue[dict[str, str] | None] = asyncio.Queue(maxsize=8)
    audio_pending = bytearray()

    async def publish(event: dict[str, str]) -> None:
        await queue.put(event)

    async def publish_audio_chunk(pcm: bytes) -> None:
        await publish(
            {"type": "audio", "data": base64.b64encode(pcm).decode("ascii")}
        )

    async def audio_sink(pcm: bytes) -> None:
        if len(pcm) % 2:
            raise RuntimeError("GPT Audio Mini returned an incomplete PCM16 sample")
        audio_pending.extend(pcm)
        while len(audio_pending) >= TEXT_AUDIO_PCM_CHUNK_BYTES:
            piece = bytes(audio_pending[:TEXT_AUDIO_PCM_CHUNK_BYTES])
            del audio_pending[:TEXT_AUDIO_PCM_CHUNK_BYTES]
            await publish_audio_chunk(piece)

    async def flush_audio_tail() -> None:
        if audio_pending:
            await publish_audio_chunk(bytes(audio_pending))
            audio_pending.clear()

    async def run_turn() -> None:
        cancelled = False
        try:
            async with provider_budget_scope(settings.voice_test_mode) as budget:
                try:
                    audio_model_turn = request.app.state.openrouter_audio_mini.create_turn(
                        audio_sink=audio_sink,
                        trace_id=trace.trace_id,
                    )

                    async def token_sink(token: str, _session_id: str) -> None:
                        await publish({"type": "text_delta", "text": token})

                    result = await stream_turn(
                        text=body.text,
                        session_id=body.session_id,
                        memory=request.app.state.memory,
                        context=request.app.state.context,
                        ai=audio_model_turn,
                        tts=request.app.state.tts,
                        token_sink=token_sink,
                        audio_sink=None,
                        audio_stream_sink=None,
                        voice_trace=trace,
                        spoken_reply=True,
                    )
                    await flush_audio_tail()
                    trace.mark("device_text_audio_complete", provider="openrouter_gpt_audio_mini")
                    await publish(
                        {
                            "type": "complete",
                            "session_id": result.session_id,
                            "trace_id": trace.trace_id,
                        }
                    )
                finally:
                    await log_budget_summary(budget, trace_id=trace.trace_id)
        except asyncio.CancelledError:
            cancelled = True
            raise
        except Exception as error:
            # Preserve any valid partial audio before sending a stream error.
            try:
                await flush_audio_tail()
            except Exception as flush_error:
                logger.warning(
                    "Could not flush partial device audio: %s",
                    type(flush_error).__name__,
                )
            logger.exception(
                "Device text-audio turn failed device_id=%s trace_id=%s",
                device_id,
                trace.trace_id,
            )
            # Keep provider details and request text out of this device stream.
            await publish(
                {"type": "error", "message": f"Bella could not finish this turn ({type(error).__name__})."}
            )
        finally:
            if not cancelled:
                await queue.put(None)

    async def event_stream():
        task: asyncio.Task[None] | None = None
        try:
            # Advertise the provider PCM format before any paid request begins.
            yield (
                json.dumps(
                    {
                        "type": "ready",
                        "codec": "pcm_s16le",
                        "sample_rate_hz": 24_000,
                        "channels": 1,
                        "bits_per_sample": 16,
                        "trace_id": trace.trace_id,
                    },
                    separators=(",", ":"),
                )
                + "\n"
            ).encode("utf-8")
            task = asyncio.create_task(run_turn())
            while True:
                event = await queue.get()
                if event is None:
                    break
                yield (json.dumps(event, separators=(",", ":")) + "\n").encode("utf-8")
        finally:
            if task is not None and not task.done():
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)
            await request.app.state.voice_turn_gate.release()

    return StreamingResponse(
        event_stream(),
        media_type="application/x-ndjson",
        headers={"Cache-Control": "no-store", "X-Accel-Buffering": "no"},
    )
