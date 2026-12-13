"""Cached series hits, instant replies and the filler + pending stream for cache misses."""

from __future__ import annotations

import asyncio
import hashlib
from pathlib import Path

from fastapi.testclient import TestClient

from app.config import AppConfig
from app.intent_rules import parse_intent
from app.main import create_app
from app.models import ParentSettings, StoryInfo
from app.skills.base import SkillDecision, SkillDependencies
from app.skills.fairy_tale import FairyTaleSkill, play_reply_for_story
from app.storage import Storage
from app.story_selector import extract_story_series_key, spoken_story_title
from app.tts import STANDARD_ACTION_REPLIES, format_play_story_reply
from app.youtube import YouTubeSafeResolver

GOAT_TITLES = [
    ("yt_goat00001", "Sói và bảy chú dê con - Câu chuyện ở trang trại | KONDOSAN Vietnamese", "KONDOSAN Vietnamese - Truyện cổ tích", 7),
    ("yt_goat00002", "Sói và bảy chú dê con - Chuyến phiêu lưu đến thành phố New York | KONDOSAN Vietnamese", "KONDOSAN Vietnamese - Truyện cổ tích", 35),
    ("yt_goat00003", "Chó Sói và Bảy Chú Dê Con câu chuyện cổ tích hoạt hình phim", "Câu chuyện cổ tích việt nam", 1),
    ("yt_goat00004", "🐐🐺 BẢY CHÚ DÊ CON | Truyện Cổ Tích Cho Bé", "Vườn Truyện Cổ Tích", 2),
]


def _seed(storage: Storage, audio_dir: Path) -> None:
    for sid, title, channel, plays in GOAT_TITLES:
        (audio_dir / f"{sid}.mp3").write_bytes(b"ID3" + b"0" * 64)
        storage.upsert_story(
            story_id=sid, youtube_id=sid[3:], title=title, channel=channel, duration_sec=300,
            query_hint=title.split("|")[0], file_path=str(audio_dir / f"{sid}.mp3"), size_bytes=67,
            mark_played=False,
        )
        for _ in range(plays):
            storage.mark_story_played(sid)


def test_goat_titles_share_one_series_and_short_spoken_title() -> None:
    keys = {extract_story_series_key(t, channel=c) for _, t, c, _ in GOAT_TITLES}
    assert keys == {"soi va bay chu de con"}
    assert spoken_story_title(GOAT_TITLES[2][1], GOAT_TITLES[2][2]) == "Chó Sói và Bảy Chú Dê Con"
    assert spoken_story_title(GOAT_TITLES[3][1], GOAT_TITLES[3][2]) == "Bảy chú dê con"
    assert spoken_story_title("Sự tích trầu cau, câu chuyện cảm động") == "Sự tích trầu cau"


def test_misheard_goat_request_matches_the_series() -> None:
    for text in ("cửa chuyện bãi chú dê con", "kể chuyện bảy chú dê con", "Cái chim bãi chú dê con"):
        decision = parse_intent(text)
        assert decision.action == "play_story"
        assert decision.story_query == "Sói Và Bảy Chú Dê Con"


def test_different_last_word_is_a_different_story() -> None:
    from app.models import CachedStoryItem

    mermaid = CachedStoryItem(id="yt_mermaid001", title="Nàng Tiên Cá | KONDOSAN Vietnamese",
                              channel="KONDOSAN Vietnamese", query_hint="Nàng Tiên Cá",
                              audio_url="/api/audio/yt_mermaid001.mp3", created_at="")
    decision = parse_intent("Kể chuyện nàng tiên ốc đi", stories=[mermaid])
    assert decision.action == "play_story"
    assert decision.story_query != "Nàng Tiên Cá"


def test_cached_series_hit_rotates_least_played_episode(tmp_path: Path) -> None:
    storage = Storage(tmp_path / "db.sqlite")
    audio_dir = tmp_path / "audio"
    resolver = YouTubeSafeResolver(storage=storage, audio_dir=audio_dir,
                                   stories_meta_dir=tmp_path / "meta", tmp_dir=tmp_path / "tmp")
    _seed(storage, audio_dir)
    settings = ParentSettings()
    first = resolver.resolve_cached_story(query="Sói Và Bảy Chú Dê Con", settings=settings)
    assert first is not None and first.cached and first.id == "yt_goat00003"
    # Raw misheard transcript (no rule match) still hits the cached series, never YouTube.
    second = resolver.resolve_cached_story(query="cửa chuyện bãi chú dê con", settings=settings)
    assert second is not None and second.id in {"yt_goat00003", "yt_goat00004"}
    assert resolver.resolve_cached_story(query="Chú Chuột Tìm Trăng", settings=settings) is None
    storage.close()


class _CachedTTS:
    def __init__(self, cached: set[str]) -> None:
        self.cached = cached
        self.synth: list[str] = []

    def is_cached(self, text: str) -> bool:
        return text in self.cached

    async def synthesize(self, text: str) -> tuple[str, Path]:
        self.synth.append(text)
        self.cached.add(text)
        return hashlib.sha256(text.encode()).hexdigest()[:32], Path("x.mp3")


class _LocalOnlyYouTube:
    def __init__(self, story: StoryInfo | None) -> None:
        self.story = story
        self.pending: list[str] = []

    def resolve_cached_story(self, *, query: str, settings: ParentSettings) -> StoryInfo | None:
        return self.story

    def start_pending_resolve(self, *, query: str, settings: ParentSettings, on_resolved=None) -> str:
        self.pending.append(query)
        return "pq_test123"

    async def resolve_story(self, **_: object) -> StoryInfo:  # pragma: no cover - must not be used
        raise AssertionError("network resolve must not block the turn")


def _decision(query: str, transcript: str = "kể chuyện") -> SkillDecision:
    return SkillDecision(safe=True, transcript=transcript, action="play_story", story_query=query,
                         reply_text=format_play_story_reply(query))


def test_cached_story_uses_prewarmed_title_reply(tmp_path: Path) -> None:
    story = StoryInfo(id="yt_goat00004", title=GOAT_TITLES[3][1], channel=GOAT_TITLES[3][2],
                      audio_url="/api/audio/yt_goat00004.mp3", cached=True)
    title_reply = play_reply_for_story(story)
    assert title_reply == format_play_story_reply("Bảy chú dê con")
    tts = _CachedTTS({title_reply})
    deps = SkillDependencies(storage=None, youtube=_LocalOnlyYouTube(story), tts=tts,  # type: ignore[arg-type]
                             settings=ParentSettings())
    res = asyncio.run(FairyTaleSkill().execute(_decision("Sói Và Bảy Chú Dê Con"), deps))
    assert res.action == "play_story" and res.story is not None and res.story.cached
    assert res.reply_text == title_reply
    assert tts.synth == [title_reply]  # served from cache (synthesize returns the cached file)


def test_uncached_title_reply_falls_back_to_generic_line(tmp_path: Path) -> None:
    story = StoryInfo(id="yt_x", title="Hoàng Tử Ếch", audio_url="/api/audio/yt_x.mp3", cached=True)
    tts = _CachedTTS({STANDARD_ACTION_REPLIES["play_generic"]})
    deps = SkillDependencies(storage=None, youtube=_LocalOnlyYouTube(story), tts=tts,  # type: ignore[arg-type]
                             settings=ParentSettings())

    async def _run():
        res = await FairyTaleSkill().execute(_decision("Hoàng Tử Ếch"), deps)
        await asyncio.sleep(0)  # let the background title warm-up run
        return res

    res = asyncio.run(_run())
    assert res.reply_text == STANDARD_ACTION_REPLIES["play_generic"]
    assert format_play_story_reply("Hoàng Tử Ếch") in tts.cached


def test_cache_miss_answers_with_filler_and_pending_url() -> None:
    yt = _LocalOnlyYouTube(None)
    tts = _CachedTTS({STANDARD_ACTION_REPLIES["searching"]})
    deps = SkillDependencies(storage=None, youtube=yt, tts=tts,  # type: ignore[arg-type]
                             settings=ParentSettings())
    res = asyncio.run(FairyTaleSkill().execute(_decision("Chú Chuột Tìm Trăng"), deps))
    assert res.action == "play_story"
    assert res.reply_text == STANDARD_ACTION_REPLIES["searching"]
    assert res.story is not None and res.story.audio_url == "/api/story/pending/pq_test123.mp3"
    assert yt.pending == ["Chú Chuột Tìm Trăng"]


class _StubTTS:
    def __init__(self, tts_dir: Path) -> None:
        self.tts_dir = tts_dir

    async def synthesize(self, text: str) -> tuple[str, Path]:
        tts_id = hashlib.sha256(text.encode("utf-8")).hexdigest()[:32]
        mp3 = self.tts_dir / f"{tts_id}.mp3"
        mp3.write_bytes(b"ID3notfound")
        return tts_id, mp3


def test_pending_endpoint_streams_resolved_story_and_not_found(tmp_path: Path) -> None:
    cfg = AppConfig(device_token="tok", data_dir=tmp_path / "data")
    cfg.ensure_directories()
    app = create_app(config=cfg, tts_service=_StubTTS(cfg.tts_cache_dir))  # type: ignore[arg-type]
    yt: YouTubeSafeResolver = app.state.youtube
    (cfg.audio_cache_dir / "yt_found00001.mp3").write_bytes(b"ID3" + b"1" * 100)
    found = StoryInfo(id="yt_found00001", title="Hoàng Tử Ếch", audio_url="/api/audio/yt_found00001.mp3")

    async def _fake_resolve(*, query: str, settings: ParentSettings, **_: object):
        return found if "ech" in query else None

    yt.resolve_story = _fake_resolve  # type: ignore[method-assign]
    with TestClient(app) as client:
        async def _start(q: str) -> str:
            # A slow hook (cold title TTS) must never hold back the story audio.
            return yt.start_pending_resolve(query=q, settings=ParentSettings(),
                                            on_resolved=lambda _s: asyncio.sleep(5))

        pid_ok = client.portal.call(_start, "hoang tu ech")
        r = client.get(f"/api/story/pending/{pid_ok}.mp3", headers={"Range": "bytes=0-9"})
        assert r.status_code == 206 and r.content == b"ID3" + b"1" * 7
        assert yt.real_story_id(pid_ok) == "yt_found00001"

        pid_none = client.portal.call(_start, "khong co")
        r2 = client.get(f"/api/story/pending/{pid_none}.mp3")
        assert r2.status_code == 200 and r2.content == b"ID3notfound"
        assert client.get("/api/story/pending/pq_unknown.mp3").status_code == 404
    app.state.storage.close()
