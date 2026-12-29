from typing import Annotated, Unpack

import click

from vectordb_bench.backend.clients import DB
from vectordb_bench.cli.cli import (
    CommonTypedDict,
    cli,
    click_parameter_decorators_from_typed_dict,
    run,
)


class RapidsSETypedDict(CommonTypedDict):
    host: Annotated[str, click.option("--host", type=str, help="sevecd host", default="127.0.0.1")]
    port: Annotated[int, click.option("--port", type=int, help="sevecd port", default=9200)]
    nlist: Annotated[int, click.option("--nlist", type=int, help="groups of rows (0: every row is read)", default=0)]
    nprobe: Annotated[int, click.option("--nprobe", type=int, help="groups read by a query", default=0)]
    sq8: Annotated[bool, click.option("--sq8/--no-sq8", help="scan one byte a dimension, floats decide", default=True)]
    rerank: Annotated[int, click.option("--rerank", type=int, help="rows compared exactly, times k", default=4)]
    bq: Annotated[bool, click.option("--bq/--no-bq", help="scan one bit a dimension first", default=False)]
    bq_over: Annotated[int, click.option("--bq-over", type=int, help="rows kept by the bits, times k", default=20)]
    hnsw_m: Annotated[int, click.option("--hnsw-m", type=int, help="graph: links a row (0: no graph)", default=0)]
    efc: Annotated[int, click.option("--efc", type=int, help="graph: list size at the build", default=200)]
    ef: Annotated[int, click.option("--ef", type=int, help="graph: list size of a search", default=0)]


@cli.command()
@click_parameter_decorators_from_typed_dict(RapidsSETypedDict)
def RapidsSE(**parameters: Unpack[RapidsSETypedDict]):
    from .config import RapidsSEConfig, RapidsSEIndexConfig

    run(
        db=DB.RapidsSE,
        db_config=RapidsSEConfig(db_label=parameters["db_label"], host=parameters["host"], port=parameters["port"]),
        db_case_config=RapidsSEIndexConfig(
            nlist=parameters["nlist"],
            nprobe=parameters["nprobe"],
            sq8=parameters["sq8"],
            rerank=parameters["rerank"],
            bq=parameters["bq"],
            bq_over=parameters["bq_over"],
            hnsw_m=parameters["hnsw_m"],
            efc=parameters["efc"],
            ef=parameters["ef"],
        ),
        **parameters,
    )
