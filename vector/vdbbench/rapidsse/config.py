from pydantic import BaseModel

from ..api import DBCaseConfig, DBConfig, MetricType


class RapidsSEConfig(DBConfig):
    host: str = "127.0.0.1"
    port: int = 9200

    def to_dict(self) -> dict:
        return {"host": self.host, "port": self.port}


class RapidsSEIndexConfig(BaseModel, DBCaseConfig):
    """Rows grouped by nearest centre (nlist, 0: none), one byte a dimension (sq8) and one bit a
    dimension (bq) as cheaper first passes, the floats decide the answer."""

    metric_type: MetricType | None = None
    nlist: int = 0
    nprobe: int = 0
    sq8: bool = True
    rerank: int = 4
    bq: bool = False
    bq_over: int = 20

    def index_param(self) -> dict:
        return {"nlist": self.nlist, "sq8": self.sq8, "rerank": self.rerank, "bq": self.bq, "bq_over": self.bq_over}

    def search_param(self) -> dict:
        return {"nprobe": self.nprobe}
