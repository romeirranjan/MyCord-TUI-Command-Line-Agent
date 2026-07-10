FROM gcc:13

WORKDIR /app

COPY server.c common.h Makefile ./

RUN make server

EXPOSE 8080

CMD ["./server", "--port", "8080"]
