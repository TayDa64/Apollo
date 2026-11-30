"""Strategy registry for dynamic genre loading."""
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Union
from .base import GenreStrategy


class StrategyRegistry:
    """
    Registry for genre strategies with auto-discovery.
    
    Provides a centralized way to look up the appropriate strategy
    for any genre. Supports:
    - Multiple genre aliases per strategy
    - Lazy initialization (strategies loaded on first access)
    - Default fallback for unknown genres
    
    Usage:
        strategy = StrategyRegistry.get_or_default('trap')
        drums = strategy.generate_drums(section, parsed, tension)
    """
    
    _strategies: Dict[str, GenreStrategy] = {}
    _initialized: bool = False
    
    @classmethod
    def register(cls, strategy: GenreStrategy) -> None:
        """
        Register a strategy for its genre(s).
        
        The strategy will be registered under all names returned by
        its supported_genres property.
        """
        for genre in strategy.supported_genres:
            cls._strategies[genre.lower()] = strategy
    
    @classmethod
    def get(
        cls,
        genre: str,
        *,
        search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    ) -> Optional[GenreStrategy]:
        """
        Get strategy for a genre, or None if not found.

        Falls back automatically to ``DeclarativeGenreStrategy`` whenever
        ``genre`` (or an alias) resolves to a registered ``GenrePack v1``
        (built-in or drop-in YAML under ``~/.apollo/genre_packs/``).
        
        Args:
            genre: Genre name (case-insensitive)
            search_dirs: Optional custom GenrePack search directories
            
        Returns:
            GenreStrategy instance or None
        """
        cls._ensure_initialized()
        key = str(genre or "").strip().lower()
        if not key:
            return None
        # When custom search_dirs are explicitly supplied, check declarative packs first
        if search_dirs is not None:
            decl = cls._resolve_declarative_strategy(genre, search_dirs=search_dirs)
            if decl is not None:
                return decl
        strategy = cls._strategies.get(key)
        if strategy is not None:
            return strategy
        return cls._resolve_declarative_strategy(genre, search_dirs=search_dirs)

    @classmethod
    def _resolve_declarative_strategy(
        cls,
        genre: str,
        *,
        search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    ) -> Optional[GenreStrategy]:
        """Resolve a ``GenrePack v1`` into a ``DeclarativeGenreStrategy`` if available."""
        try:
            from ..genre_pack_adapter import resolve_pack
            from .declarative_strategy import DeclarativeGenreStrategy

            pack = resolve_pack(genre, search_dirs=search_dirs)
            if pack is not None:
                return DeclarativeGenreStrategy(pack)
        except Exception:
            return None
        return None
    
    @classmethod
    def get_or_default(
        cls,
        genre: str,
        *,
        search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    ) -> GenreStrategy:
        """
        Get strategy for genre, falling back to default.
        
        This is the recommended method for most use cases as it
        always returns a valid strategy.
        
        Args:
            genre: Genre name (case-insensitive)
            search_dirs: Optional custom GenrePack search directories
            
        Returns:
            GenreStrategy instance (never None)
        """
        strategy = cls.get(genre, search_dirs=search_dirs)
        if strategy is None:
            from .default_strategy import DefaultStrategy
            return DefaultStrategy()
        return strategy
    
    @classmethod
    def _ensure_initialized(cls) -> None:
        """
        Lazy-load all strategies on first access.
        
        This avoids circular import issues by deferring the import
        of concrete strategies until they're actually needed.
        """
        if cls._initialized:
            return
        
        # Import and register all strategies
        from .trap_strategy import TrapStrategy
        from .trap_soul_strategy import TrapSoulStrategy
        from .rnb_strategy import RnBStrategy
        from .lofi_strategy import LofiStrategy
        from .gfunk_strategy import GFunkStrategy
        from .house_strategy import HouseStrategy
        from .drill_strategy import DrillStrategy
        from .boom_bap_strategy import BoomBapStrategy
        from .ethiopian_strategy import (
            EthiopianStrategy,
            EthioJazzStrategy,
            EthiopianTraditionalStrategy,
            EskistaStrategy
        )
        from .default_strategy import DefaultStrategy
        from .cinematic_strategy import CinematicStrategy
        from .ambient_strategy import AmbientStrategy
        from .rock_strategy import RockStrategy
        from .jazz_strategy import JazzStrategy
        
        cls.register(TrapStrategy())
        cls.register(TrapSoulStrategy())
        cls.register(RnBStrategy())
        cls.register(LofiStrategy())
        cls.register(GFunkStrategy())
        cls.register(HouseStrategy())
        cls.register(EthiopianStrategy())
        cls.register(EthioJazzStrategy())
        cls.register(EthiopianTraditionalStrategy())
        cls.register(EskistaStrategy())
        cls.register(DefaultStrategy())
        cls.register(DrillStrategy())      # overrides 'drill' from TrapStrategy
        cls.register(BoomBapStrategy())    # overrides 'boom_bap'/'boombap' from DefaultStrategy
        cls.register(CinematicStrategy())  # cinematic/orchestral/film_score/soundtrack/epic
        cls.register(AmbientStrategy())    # ambient/atmospheric/soundscape
        cls.register(RockStrategy())       # rock/classic_rock/alternative_rock/grunge/punk_rock/indie_rock
        cls.register(JazzStrategy())       # generic small-combo jazz only; ethio_jazz remains EthiopianStrategy-owned
        
        cls._initialized = True
    
    @classmethod
    def list_genres(cls) -> List[str]:
        """
        List all registered genre names (built-in strategies + resolved GenrePack v1 IDs).
        
        Returns:
            List of all genre names (including aliases)
        """
        cls._ensure_initialized()
        names = list(cls._strategies.keys())
        try:
            from ..genre_pack_adapter import list_registered_pack_ids

            for pid in list_registered_pack_ids():
                if pid.lower() not in names:
                    names.append(pid.lower())
        except Exception:
            pass
        return names
    
    @classmethod
    def reset(cls) -> None:
        """
        Reset the registry (mainly for testing).
        
        Clears all registered strategies and resets initialization flag.
        """
        cls._strategies.clear()
        cls._initialized = False
