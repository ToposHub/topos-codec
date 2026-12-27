"""Keep native input buffers alive until the last NumPy view is released."""
import queue
import weakref

import numpy as np


def _return_pooled_pixels(cache: queue.LifoQueue[np.ndarray], pixels: np.ndarray) -> None:
    try:
        cache.put_nowait(pixels)
    except queue.Full:
        pass


class PooledPixelBuffer:
    """Keep an allocation leased through NumPy views and FFmpeg AVBufferRefs."""

    def __init__(self, pixels: np.ndarray, cache: queue.LifoQueue[np.ndarray]) -> None:
        self.__array_interface__ = pixels.__array_interface__
        weakref.finalize(self, _return_pooled_pixels, cache, pixels)
