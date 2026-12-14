import base64
import json
from types import SimpleNamespace

from fastapi import FastAPI
from fastapi.testclient import TestClient

from app.core.config import Settings
from app.device.http import router as device_http_router
from app.services.request_limits import CapacityGate, SlidingWindowRateLimiter

DEVICE_ID = "bella-test"
DEVICE_TOKEN = "test-device-token-long-enough-for-schema"


def _app(
    tmp_path,
    *,
    auth_required: bool = True,
    voice_requests_per_minute: int = 10,
) -> FastAPI:
    app = FastAPI()
    app.state.settings = Settings(
        environment="test",
        openrouter_api_key="offline-test-key",
        device_auth_tokens={DEVICE_ID: DEVICE_TOKEN},
        device_auth_required=auth_required,
        voice_requests_per_minute=voice_requests_per_minute,
        storage_dir=tmp_path,
    )
    app.state.rate_limiter = SlidingWindowRateLimiter()
    app.state.voice_turn_gate = CapacityGate(1)
    app.state.memory = object()
    app.state.context = object()
    app.state.tts = object()
    app.state.openrouter_audio_mini = SimpleNamespace(
        create_turn=lambda **kwargs: SimpleNamespace(audio_sink=kwargs["audio_sink"])
    )
    app.include_router(device_http_router)
    return app


def test_device_text_audio_streams_text_and_bounded_pcm_chunks(tmp_path, monkeypatch) -> None:
    import app.device.http as device_http

    pcm = bytes(range(256)) * 24 + b"\x34\x12"

    async def fake_stream_turn(**kwargs):
        await kwargs["token_sink"]("Hello ", "session-1")
        # Provider SSE audio may arrive in arbitrary partial PCM segments.
        await kwargs["ai"].audio_sink(pcm[:1000])
        await kwargs["ai"].audio_sink(pcm[1000:4000])
        await kwargs["ai"].audio_sink(pcm[4000:])
        await kwargs["token_sink"]("there.", "session-1")
        return SimpleNamespace(session_id="session-1", reply="Hello there.")

    monkeypatch.setattr(device_http, "stream_turn", fake_stream_turn)
    app = _app(tmp_path)

    with TestClient(app) as client:
        response = client.post(
            f"/api/device/{DEVICE_ID}/text-audio",
            headers={"Authorization": f"Bearer {DEVICE_TOKEN}"},
            json={"text": "Say hello", "session_id": "session-0"},
        )

    assert response.status_code == 200
    assert response.headers["content-type"].startswith("application/x-ndjson")
    events = [json.loads(line) for line in response.text.splitlines()]
    assert events[0]["type"] == "ready"
    assert events[0]["codec"] == "pcm_s16le"
    assert events[0]["sample_rate_hz"] == 24_000
    assert "".join(event["text"] for event in events if event["type"] == "text_delta") == "Hello there."
    audio_events = [event for event in events if event["type"] == "audio"]
    assert [len(base64.b64decode(event["data"])) for event in audio_events] == [3072, 3072, 2]
    assert b"".join(base64.b64decode(event["data"]) for event in audio_events) == pcm
    assert events[-1]["type"] == "complete"
    assert events[-1]["session_id"] == "session-1"


def test_device_text_audio_obeys_device_auth_policy(tmp_path, monkeypatch) -> None:
    import app.device.http as device_http

    async def forbidden_provider_call(**kwargs):
        raise AssertionError("provider must not be called without authorization")

    monkeypatch.setattr(device_http, "stream_turn", forbidden_provider_call)
    app = _app(tmp_path)

    with TestClient(app) as client:
        response = client.post(
            f"/api/device/{DEVICE_ID}/text-audio", json={"text": "Say hello"}
        )

    assert response.status_code == 401


def test_device_text_audio_can_follow_explicit_demo_tokenless_setting(tmp_path, monkeypatch) -> None:
    import app.device.http as device_http

    async def fake_stream_turn(**kwargs):
        await kwargs["token_sink"]("Hi.", "session-demo")
        await kwargs["ai"].audio_sink(b"\x01\x00\x02\x00")
        return SimpleNamespace(session_id="session-demo", reply="Hi.")

    monkeypatch.setattr(device_http, "stream_turn", fake_stream_turn)
    app = _app(tmp_path, auth_required=False)

    with TestClient(app) as client:
        response = client.post(
            f"/api/device/{DEVICE_ID}/text-audio", json={"text": "Say hi"}
        )

    events = [json.loads(line) for line in response.text.splitlines()]
    assert response.status_code == 200
    assert events[-1]["type"] == "complete"


def test_tokenless_text_audio_quota_cannot_be_bypassed_by_changing_device_id(
    tmp_path, monkeypatch
) -> None:
    import app.device.http as device_http

    async def fake_stream_turn(**kwargs):
        await kwargs["token_sink"]("Hi.", "session-demo")
        await kwargs["ai"].audio_sink(b"\x01\x00\x02\x00")
        return SimpleNamespace(session_id="session-demo", reply="Hi.")

    monkeypatch.setattr(device_http, "stream_turn", fake_stream_turn)
    app = _app(
        tmp_path,
        auth_required=False,
        voice_requests_per_minute=1,
    )

    with TestClient(app) as client:
        first = client.post(
            f"/api/device/{DEVICE_ID}/text-audio", json={"text": "Say hi"}
        )
        second = client.post(
            "/api/device/another-esp/text-audio", json={"text": "Say hi"}
        )

    assert first.status_code == 200
    assert second.status_code == 429
