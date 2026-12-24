FROM python:3.13-slim
WORKDIR /app
COPY server.py ./
COPY web ./web
ENV PYTHONDONTWRITEBYTECODE=1
USER 1000:1000
EXPOSE 7440
HEALTHCHECK --interval=60s --timeout=5s --start-period=5s \
  CMD ["python3", "-c", "import os,urllib.request as u; u.urlopen('http://127.0.0.1:'+os.environ.get('PORT','7440')+'/healthz', timeout=4)"]
CMD ["python3", "server.py"]
